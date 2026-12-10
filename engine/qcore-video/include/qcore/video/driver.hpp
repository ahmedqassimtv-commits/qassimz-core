// qcore::video::decode_driver — the loop that joins a scheduler to a backend
// (video Stage B).
//
// The scheduler decides what to ask for and in what order; the backend answers;
// the driver is the small piece in between that keeps the two honest. It owns
// the scheduler and borrows a backend for the length of one pump(), so a test
// can drive the real scheduler through a real backend and assert on what the
// caller sees.
//
// What the driver checks, because the scheduler cannot:
//
//   - a backend that reports `ended` while requests it was given are still
//     unanswered is kVideoBackendEndedEarly: the frames are lost, and a caller
//     that took the end at its word would play a truncated sequence;
//   - a backend that has stopped accepting work while its requests are
//     unanswered is kVideoBackendStalled: it has stopped without reporting
//     ended or failed, which is the one thing the seam requires it not to do;
//   - a backend that reports `failed` is kVideoBackendFailed, with the
//     backend's own code and message in the driver's text.
//
// What it does not check, and cannot: a backend that is still accepting work
// and still answering nothing. That is a slow decoder, not a broken contract,
// and the guard for it is a clock, which belongs to the host above this seam.
//
// Everything the scheduler already refuses stays refused: a wrong timestamp is
// kVideoTimestampMismatch, a response for a frame nobody asked for is
// kVideoUnknownRequest, an image of another shape is kVideoResponseMismatch.
// The driver passes those errors through rather than re-testing them.
#pragma once

#include <cstddef>
#include <optional>

#include "qcore/result.hpp"
#include "qcore/video/backend.hpp"
#include "qcore/video/scheduler.hpp"

namespace qcore::video {

class decode_driver {
 public:
  // A driver whose scheduler options describe work it can actually do; the
  // refusals are the scheduler's own.
  [[nodiscard]] static result<decode_driver> create(scheduler_options options);

  decode_driver(const decode_driver&) = delete;
  decode_driver& operator=(const decode_driver&) = delete;
  decode_driver(decode_driver&&) noexcept = default;
  decode_driver& operator=(decode_driver&&) noexcept = default;
  ~decode_driver() = default;

  // Queues a request, or answers it from the cache without touching the
  // backend at all.
  [[nodiscard]] result<void> submit(frame_request request);

  // One turn of the loop: hand the backend every request the scheduler will
  // hand out, then take every frame the backend has, and check its state when
  // it has nothing more to give. The caller decides how often to call this,
  // because the seam has no clock.
  [[nodiscard]] result<void> pump(decode_backend& backend);

  // The next finished frame in presentation order, or nullopt while the lowest
  // finished frame still waits for a lower-numbered one.
  [[nodiscard]] std::optional<frame_response> take_ready() {
    return scheduler_.take_ready();
  }

  [[nodiscard]] const decode_scheduler& scheduler() const noexcept { return scheduler_; }

 private:
  // Built from a scheduler that create() has already validated.
  explicit decode_driver(decode_scheduler scheduler);

  decode_scheduler scheduler_;
};

}  // namespace qcore::video
