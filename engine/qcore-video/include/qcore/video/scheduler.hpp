// qcore::video::decode_scheduler — the skeleton that turns a sequence's frame
// requests into an order a decoder can follow, and finished frames back into
// presentation order (video Stage A).
//
// What it guarantees, and the whole of what it guarantees:
//
//   - Requests are handed out in ascending frame number, at most
//     max_in_flight at a time. A decoder is never asked for frame 5 while
//     frame 4 is still queued behind it.
//   - A request whose frame is already in the cache is answered from the cache
//     and never handed out at all.
//   - Responses are handed back in ascending frame number. A frame that
//     finishes early is held while any request with a lower frame number is
//     still queued or in flight, so the caller sees a sequence, not a set.
//   - The timestamp is the scheduler's own: a response whose
//     presentation_ticks is not frames_to_ticks(frame_number, rate) is refused
//     with kVideoTimestampMismatch rather than passed on. A worker that reports
//     a wrong time is the one bug a player cannot recover from quietly.
//   - One scheduler serves one sequence. A request for another sequence is
//     refused while work for the first is held (kVideoSequenceMismatch), which
//     is what keeps "the next frame" a single answer. A pipeline with two
//     sequences creates two schedulers.
//
// What it does not do: it does not decode, does not thread, does not time
// anything, and does not decide how many frames ahead a player should read.
// next_request() is the hand-out, deliver() is the hand-back, and the caller
// owns the loop in between.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "qcore/result.hpp"
#include "qcore/video/frame_cache.hpp"
#include "qcore/video/request.hpp"

namespace qcore::video {

// The pending queue is bounded, so a producer that submits faster than a worker
// decodes fails at a named limit instead of growing a vector until the process
// dies.
inline constexpr std::size_t kMaxPendingRequests = 4096;

struct scheduler_options {
  // The frame cache's whole budget in bytes.
  std::size_t cache_bytes = kMaxFrameBytes;
  // How many requests may be handed out and not yet delivered.
  std::size_t max_in_flight = 4;
  // How many requests may wait to be handed out.
  std::size_t max_pending = kMaxPendingRequests;
};

class decode_scheduler {
 public:
  // A scheduler whose options describe work it can actually do. Refuses
  // max_in_flight or max_pending of zero with kVideoInvalidSchedulerOptions:
  // a scheduler that can never hand out work is a misconfiguration, and a
  // silent one would look like a hang.
  [[nodiscard]] static result<decode_scheduler> create(scheduler_options options);

  decode_scheduler(const decode_scheduler&) = delete;
  decode_scheduler& operator=(const decode_scheduler&) = delete;
  decode_scheduler(decode_scheduler&&) noexcept = default;
  decode_scheduler& operator=(decode_scheduler&&) noexcept = default;
  ~decode_scheduler() = default;

  // Queues a request, or answers it from the cache. Refuses an unanswerable
  // request (validate()), a duplicate frame number or request id
  // (kVideoDuplicateRequest), another sequence (kVideoSequenceMismatch), and a
  // full pending queue (kVideoPendingLimitReached).
  [[nodiscard]] result<void> submit(frame_request request);

  // The next request the decoder should serve, or nullopt when nothing is
  // queued or max_in_flight is reached. The request leaves the queue here.
  [[nodiscard]] std::optional<frame_request> next_request();

  // A finished frame. Refuses an id that is not outstanding
  // (kVideoUnknownRequest), another sequence (kVideoSequenceMismatch), another
  // frame number or an image of another shape (kVideoResponseMismatch), a null
  // image (kInvalidArgument), and a timestamp the rate does not produce
  // (kVideoTimestampMismatch). A delivered frame is inserted into the cache;
  // a cache that refuses it (larger than the whole budget) does not fail the
  // delivery, because the cache is an optimisation and the frame is real.
  //
  // A delivery commits before it releases: the frame is stored in the cache
  // and queued for the caller first, and the request leaves the in-flight set
  // last, so a failure while committing leaves the request deliverable instead
  // of losing the frame.
  [[nodiscard]] result<void> deliver(frame_response response);

  // Puts a request that was handed out back in the queue. The scheduler moves a
  // request from the queue to the in-flight set inside next_request(), before
  // the caller has done anything with it, so a caller whose hand-off failed
  // (a backend that refused the request) owns the undo. A request that is not
  // in flight is ignored, so this is safe to call on any refusal path.
  //
  // It returns a result because growing the queue can fail: a bad_alloc is
  // reported as kVideoAllocationFailed rather than escaping, and when it
  // happens the request is left where it was, in flight, so a failed undo is
  // still a no-op on the scheduler.
  [[nodiscard]] result<void> return_to_queue(const frame_request& request);

  // The next finished frame in presentation order, or nullopt when the lowest
  // finished frame is still waiting for a lower-numbered one.
  [[nodiscard]] std::optional<frame_response> take_ready();

  [[nodiscard]] std::size_t pending() const noexcept { return pending_.size(); }
  [[nodiscard]] std::size_t in_flight() const noexcept {
    return in_flight_.size();
  }
  [[nodiscard]] std::size_t ready() const noexcept { return ready_.size(); }

  [[nodiscard]] const frame_cache& cache() const noexcept { return cache_; }

 private:
  // Already validated by create(); the constructor is the trusted path.
  explicit decode_scheduler(scheduler_options options);

  [[nodiscard]] bool holds_request_id(std::uint64_t request_id) const noexcept;
  [[nodiscard]] bool holds_frame_number(std::int64_t frame_number) const noexcept;

  scheduler_options options_;
  frame_cache cache_;
  std::optional<std::uint64_t> sequence_;
  std::vector<frame_request> pending_;
  std::vector<frame_request> in_flight_;
  std::vector<frame_response> ready_;
};

}  // namespace qcore::video
