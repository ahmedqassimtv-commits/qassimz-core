// qcore::video decode scheduler: hand requests out in frame order, hand frames
// back in presentation order, and own the timestamp (video Stage A).
#include "qcore/video/scheduler.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "detail/error_util.hpp"

namespace qcore::video {
namespace {

[[nodiscard]] result<void> scheduler_refused(int code, std::string message) {
  return result<void>::err(detail::video_error(code, std::move(message)));
}

[[nodiscard]] std::string describe_rate(media::rational_rate rate) {
  return std::to_string(rate.num) + "/" + std::to_string(rate.den);
}

}  // namespace

result<decode_scheduler> decode_scheduler::create(scheduler_options options) {
  if (options.max_in_flight == 0U) {
    return result<decode_scheduler>::err(detail::video_error(
        errors::kVideoInvalidSchedulerOptions,
        "max_in_flight must be at least 1: a scheduler that can never hand out "
        "work is a misconfiguration"));
  }
  if (options.max_pending == 0U) {
    return result<decode_scheduler>::err(detail::video_error(
        errors::kVideoInvalidSchedulerOptions,
        "max_pending must be at least 1: a queue that can hold nothing would "
        "refuse every request"));
  }
  decode_scheduler created{options};
  return result<decode_scheduler>::ok(std::move(created));
}

decode_scheduler::decode_scheduler(scheduler_options options)
    : options_(options), cache_(options.cache_bytes) {}

bool decode_scheduler::holds_request_id(std::uint64_t request_id) const noexcept {
  const auto request_matches = [request_id](const frame_request& held) {
    return held.request_id == request_id;
  };
  if (std::any_of(pending_.begin(), pending_.end(), request_matches)) {
    return true;
  }
  if (std::any_of(in_flight_.begin(), in_flight_.end(), request_matches)) {
    return true;
  }
  return std::any_of(ready_.begin(), ready_.end(),
                     [request_id](const frame_response& held) {
                       return held.request_id == request_id;
                     });
}

bool decode_scheduler::holds_frame_number(std::int64_t frame_number) const noexcept {
  const auto request_matches = [frame_number](const frame_request& held) {
    return held.frame_number == frame_number;
  };
  if (std::any_of(pending_.begin(), pending_.end(), request_matches)) {
    return true;
  }
  if (std::any_of(in_flight_.begin(), in_flight_.end(), request_matches)) {
    return true;
  }
  return std::any_of(ready_.begin(), ready_.end(),
                     [frame_number](const frame_response& held) {
                       return held.frame_number == frame_number;
                     });
}

result<void> decode_scheduler::submit(frame_request request) {
  const auto checked = validate(request);
  if (!checked.has_value()) {
    return result<void>::err(checked.error());
  }
  const bool holds_work = !pending_.empty() || !in_flight_.empty() || !ready_.empty();
  if (sequence_.has_value() && sequence_.value() != request.sequence_id && holds_work) {
    return scheduler_refused(
        errors::kVideoSequenceMismatch,
        "this scheduler is serving sequence " + std::to_string(sequence_.value()) +
            " and still holds work for it; sequence " +
            std::to_string(request.sequence_id) + " needs its own scheduler");
  }
  if (holds_request_id(request.request_id)) {
    return scheduler_refused(errors::kVideoDuplicateRequest,
                             "request id " + std::to_string(request.request_id) +
                                 " is already held");
  }
  if (holds_frame_number(request.frame_number)) {
    return scheduler_refused(errors::kVideoDuplicateRequest,
                             "frame " + std::to_string(request.frame_number) +
                                 " of sequence " +
                                 std::to_string(request.sequence_id) +
                                 " is already held");
  }
  // A hit is answered here and never becomes a decode request.
  std::shared_ptr<frame> cached = cache_.find(key_for(request));
  if (cached != nullptr) {
    const auto response = make_response(request, std::move(cached));
    if (!response.has_value()) {
      return result<void>::err(response.error());
    }
    frame_response built = response.value();
    sequence_ = request.sequence_id;
    ready_.push_back(std::move(built));
    return result<void>::ok();
  }
  if (pending_.size() >= options_.max_pending) {
    return scheduler_refused(errors::kVideoPendingLimitReached,
                             "the pending queue holds " +
                                 std::to_string(pending_.size()) +
                                 " requests, which is its limit");
  }
  sequence_ = request.sequence_id;
  pending_.push_back(request);
  return result<void>::ok();
}

std::optional<frame_request> decode_scheduler::next_request() {
  if (in_flight_.size() >= options_.max_in_flight || pending_.empty()) {
    return std::nullopt;
  }
  const auto lowest = std::min_element(
      pending_.begin(), pending_.end(),
      [](const frame_request& left, const frame_request& right) {
        return left.frame_number < right.frame_number;
      });
  frame_request next = *lowest;
  pending_.erase(lowest);
  in_flight_.push_back(next);
  return next;
}

result<void> decode_scheduler::deliver(frame_response response) {
  const auto outstanding = std::find_if(
      in_flight_.begin(), in_flight_.end(),
      [&response](const frame_request& held) {
        return held.request_id == response.request_id;
      });
  if (outstanding == in_flight_.end()) {
    return scheduler_refused(errors::kVideoUnknownRequest,
                             "request id " + std::to_string(response.request_id) +
                                 " is not in flight");
  }
  const frame_request request = *outstanding;
  if (request.sequence_id != response.sequence_id) {
    return scheduler_refused(errors::kVideoSequenceMismatch,
                             "the response names sequence " +
                                 std::to_string(response.sequence_id) +
                                 " and the request is for sequence " +
                                 std::to_string(request.sequence_id));
  }
  if (request.frame_number != response.frame_number) {
    return scheduler_refused(errors::kVideoResponseMismatch,
                             "the response answers frame " +
                                 std::to_string(response.frame_number) +
                                 " and the request is for frame " +
                                 std::to_string(request.frame_number));
  }
  if (response.image == nullptr) {
    return scheduler_refused(qcore::errors::kInvalidArgument,
                             "a delivered frame needs an image");
  }
  if (response.image->format() != request.format ||
      !(response.image->shape() == request.shape)) {
    return scheduler_refused(errors::kVideoResponseMismatch,
                             "the image is " + std::to_string(response.image->width()) +
                                 "x" + std::to_string(response.image->height()) +
                                 " and frame " +
                                 std::to_string(request.frame_number) +
                                 " was asked for at " +
                                 std::to_string(request.shape.width) + "x" +
                                 std::to_string(request.shape.height));
  }
  const auto expected = ticks_for_frame(request.frame_number, request.rate);
  if (!expected.has_value()) {
    return result<void>::err(expected.error());
  }
  if (expected.value() != response.presentation_ticks) {
    return scheduler_refused(errors::kVideoTimestampMismatch,
                             "frame " + std::to_string(request.frame_number) +
                                 " at " + describe_rate(request.rate) + " is at " +
                                 std::to_string(expected.value()) +
                                 " ticks and the response says " +
                                 std::to_string(response.presentation_ticks));
  }
  in_flight_.erase(outstanding);
  // The cache is an optimisation, so a frame it refuses (larger than its whole
  // budget) is still a delivered frame: the refusal is dropped here on
  // purpose, and a second request for that frame is a miss that decodes again.
  const auto stored = cache_.insert(key_for(request), response.image);
  (void)stored;
  ready_.push_back(std::move(response));
  return result<void>::ok();
}

std::optional<frame_response> decode_scheduler::take_ready() {
  if (ready_.empty()) {
    return std::nullopt;
  }
  const auto lowest = std::min_element(
      ready_.begin(), ready_.end(),
      [](const frame_response& left, const frame_response& right) {
        return left.frame_number < right.frame_number;
      });
  const std::int64_t frame_number = lowest->frame_number;
  // A frame is held while any lower-numbered request is still queued or in
  // flight: a caller that takes frames in the order it gets them therefore
  // sees a sequence, not a set.
  const auto held_back = [frame_number](const frame_request& held) {
    return held.frame_number < frame_number;
  };
  if (std::any_of(pending_.begin(), pending_.end(), held_back)) {
    return std::nullopt;
  }
  if (std::any_of(in_flight_.begin(), in_flight_.end(), held_back)) {
    return std::nullopt;
  }
  frame_response out = std::move(*lowest);
  ready_.erase(lowest);
  return out;
}

}  // namespace qcore::video
