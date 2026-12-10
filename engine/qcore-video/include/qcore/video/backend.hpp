// qcore::video::decode_backend — the seam a decoder sits behind (video
// Stage B).
//
// The seam is a pull interface with an explicit terminal state. It is not a
// callback, and it has no clock:
//
//   - submit() hands the backend one request and may refuse it.
//   - poll() asks what happened next: a finished frame, a terminal state, or
//     "still running, nothing yet".
//   - status() reports the terminal state, which is separate from any frame:
//     running, ended, or failed, plus whether the backend will take more work.
//
// There is no wall-clock timeout in this seam and no bound on how many times a
// caller may poll. A real guard against a decoder that hangs is a host concern,
// above the seam, and it belongs there: a timeout inside the seam would turn a
// slow decode into a false failure on a loaded machine, and a poll-count bound
// in the driver would be a second contract hidden inside the first.
//
// What the seam does promise is that a backend which has stopped says so. The
// three states are the whole vocabulary, and a backend that stops without
// reporting ended or failed has broken this contract. The driver detects that
// case without a clock: a backend that has stopped accepting work while
// requests it was given are still unanswered is stalled, and the driver reports
// kVideoBackendStalled rather than polling and hoping. A backend that is still
// accepting work and producing nothing is not stalled by this definition; it is
// merely slow, and that is the case the host's own guard is for.
//
// The division of labour, stated here because it is the line a future
// implementer needs to see: this seam detects a backend that stops, not a
// backend that lies. A backend that keeps claiming it will accept work while
// answering nothing is indistinguishable from a slow decoder at this level, and
// it is caught above, by the host's own time guard. That is not a gap in the
// seam, it is what keeps the seam testable without a clock. If a real decoder
// turns out to be unable to answer `accepting` honestly, this interface is the
// thing to revisit, and the reason will be on the record.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "qcore/result.hpp"
#include "qcore/video/frame.hpp"
#include "qcore/video/request.hpp"

namespace qcore::video {

// The backend's terminal vocabulary. `running` is the only non-terminal value;
// `ended` means the sequence is complete, `failed` means it stopped with an
// error of its own.
enum class backend_state : std::uint8_t { running, ended, failed };

// What a backend reports about itself. `accepting` is whether submit() will
// take another request right now; a backend may be running and accepting
// nothing (it is busy, or it has all the work it will take), and that is legal
// as long as it either delivers or reports a terminal state.
struct backend_status {
  backend_state state = backend_state::running;
  bool accepting = true;
  // Set only when state is failed: the backend's own error code, carried into
  // the driver's message so a log line names what the decoder said.
  int error_code = 0;
  std::string message;
};

// One thing that happened, from one poll(). `frame` is present when a frame
// finished; `state` is the backend's state after the poll. A poll may carry
// both (the last frame and then ended), and a poll may carry neither.
struct backend_event {
  backend_state state = backend_state::running;
  std::optional<frame_response> frame;
};

// The seam itself. A backend is an ordinary object with no threads of its own
// in this stage: poll() returns what is ready now, and the caller owns the
// loop.
class decode_backend {
 public:
  // A backend is a polymorphic object behind a unique_ptr: it is neither
  // copied nor moved, so all five special members are declared rather than
  // left to the compiler to imply.
  decode_backend(const decode_backend&) = delete;
  decode_backend& operator=(const decode_backend&) = delete;
  decode_backend(decode_backend&&) = delete;
  decode_backend& operator=(decode_backend&&) = delete;
  virtual ~decode_backend() = default;

  // Hands the backend one request. Refuses a request it cannot take: after a
  // terminal state, when it is not accepting, or when the request is not one
  // this backend can answer.
  [[nodiscard]] virtual result<void> submit(const frame_request& request) = 0;

  // The next thing that happened. A poll that returns `running` with no frame
  // means "nothing yet"; it is not an error, and the caller decides when to
  // ask again.
  [[nodiscard]] virtual result<backend_event> poll() = 0;

  // The backend's state, which poll() also reports. Read by the driver to tell
  // a slow backend from a stopped one.
  [[nodiscard]] virtual backend_status status() const = 0;

 protected:
  decode_backend() = default;
};

// How the reference backend is told to misbehave, so the driver's contract
// checks are exercised through the real scheduler rather than by a mock of the
// scheduler itself.
enum class reference_fault : std::uint8_t {
  none,
  // Answers requests in the reverse of the order they were submitted.
  reverse_order,
  // Reports a timestamp that is not the frame's, one tick late.
  wrong_timestamp,
  // Stops after two frames without reporting ended or failed: the case the
  // driver must surface as a stall.
  stop_silently_after_two,
  // Reports ended while a request it was given is still unanswered.
  end_early,
  // Reports failed with the code in reference_options::fault_code.
  fail_after_one,
};

struct reference_options {
  reference_fault fault = reference_fault::none;
  int fault_code = 4200;
};

// The one portable backend in this stage: it decodes nothing, and fills each
// frame with a pattern derived from the frame number, so a test can prove that
// the frame it took out of the pipeline is the frame the backend produced. A
// real decoder is a later decision, deliberately not made here.
[[nodiscard]] std::unique_ptr<decode_backend> make_reference_backend(
    reference_options options = {});

}  // namespace qcore::video
