// The driver: the loop between the scheduler and a backend, and the three
// contract checks the scheduler cannot make itself (video Stage B).
#include "qcore/video/driver.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <utility>

#include "detail/error_util.hpp"

namespace qcore::video {
namespace {

[[nodiscard]] result<void> driver_refused(int code, std::string message) {
  return result<void>::err(detail::video_error(code, std::move(message)));
}

}  // namespace

result<decode_driver> decode_driver::create(scheduler_options options) {
  auto scheduler = decode_scheduler::create(options);
  if (!scheduler.has_value()) {
    return result<decode_driver>::err(scheduler.error());
  }
  return result<decode_driver>::ok(decode_driver{std::move(scheduler).take_value()});
}

decode_driver::decode_driver(decode_scheduler scheduler)
    : scheduler_(std::move(scheduler)) {}

result<void> decode_driver::submit(frame_request request) {
  return scheduler_.submit(request);
}

result<void> decode_driver::pump(decode_backend& backend) {
  // Hand work out first: a backend with room should have something to do
  // before it is asked what it produced. next_request() stops by itself at
  // max_in_flight or when the queue is empty, so this loop is bounded by the
  // scheduler's own limits rather than by a count the driver invents.
  for (;;) {
    const std::optional<frame_request> next = scheduler_.next_request();
    if (!next.has_value()) {
      break;
    }
    const auto taken = backend.submit(next.value());
    if (!taken.has_value()) {
      // A refusal is a no-op on the pipeline, the rule in docs/ENGINE_API.md
      // section 2: the scheduler moved this request into the in-flight set
      // before the hand-off, so it goes back to the queue before the error is
      // returned. Without this the request stays counted as in flight, and the
      // next pump reads that residue as a stalled backend and reports 14015 -
      // one refused call turning into a false stall later.
      const auto undone = scheduler_.return_to_queue(next.value());
      if (!undone.has_value()) {
        // The undo itself failed, which means the pipeline could not be put
        // back. That error is the more important one to report: the backend's
        // refusal is a normal answer, a scheduler that cannot take its request
        // back is not.
        return result<void>::err(undone.error());
      }
      return result<void>::err(taken.error());
    }
  }

  // Then take everything it has. A backend may have several frames ready, so
  // the loop asks until a poll comes back empty-handed.
  for (;;) {
    auto polled = backend.poll();
    if (!polled.has_value()) {
      return result<void>::err(polled.error());
    }
    backend_event event = std::move(polled).take_value();
    if (event.frame.has_value()) {
      const auto delivered = scheduler_.deliver(std::move(event.frame.value()));
      if (!delivered.has_value()) {
        // A wrong timestamp, a response for a frame nobody asked for, an image
        // of another shape: the scheduler's refusals, passed through with the
        // text that names what was wrong.
        return result<void>::err(delivered.error());
      }
      continue;
    }
    const backend_status reported = backend.status();
    switch (reported.state) {
      case backend_state::failed:
        return driver_refused(errors::kVideoBackendFailed,
                              "the backend failed with code " +
                                  std::to_string(reported.error_code) + ": " +
                                  reported.message);
      case backend_state::ended:
        if (scheduler_.in_flight() != 0U) {
          return driver_refused(
              errors::kVideoBackendEndedEarly,
              "the backend reported ended with " +
                  std::to_string(scheduler_.in_flight()) +
                  " request(s) submitted to it and unanswered");
        }
        return result<void>::ok();
      case backend_state::running:
      default:
        if (!reported.accepting && scheduler_.in_flight() != 0U) {
          // It has stopped: no more work accepted, and requests it took are
          // unanswered. The seam requires a terminal state, so this is the
          // broken contract, not a slow decoder.
          return driver_refused(
              errors::kVideoBackendStalled,
              "the backend stopped accepting work with " +
                  std::to_string(scheduler_.in_flight()) +
                  " request(s) submitted to it and unanswered, and reported neither "
                  "ended nor failed");
        }
        return result<void>::ok();
    }
  }
}

}  // namespace qcore::video
