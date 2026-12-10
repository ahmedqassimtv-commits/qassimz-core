// qcore::video request validation, the frame timestamp, and the worker's
// response builder (video Stage A).
#include "qcore/video/request.hpp"

#include <cstdint>
#include <string>
#include <utility>

#include "detail/error_util.hpp"

namespace qcore::video {
namespace {

[[nodiscard]] result<void> request_refused(int code, std::string message) {
  return result<void>::err(detail::video_error(code, std::move(message)));
}

[[nodiscard]] std::string describe_rate(media::rational_rate rate) {
  return std::to_string(rate.num) + "/" + std::to_string(rate.den);
}

}  // namespace

result<void> validate(const frame_request& request) {
  if (!media::is_valid_rate(request.rate)) {
    return request_refused(errors::kVideoInvalidRate,
                           "rate " + describe_rate(request.rate) +
                               " is not usable: both terms must be positive");
  }
  if (request.frame_number < 0) {
    return request_refused(errors::kVideoInvalidFrameNumber,
                           "frame number " + std::to_string(request.frame_number) +
                               " is negative, and a sequence is numbered from zero");
  }
  if (request.request_id == 0U) {
    return request_refused(qcore::errors::kInvalidArgument,
                           "request id 0 cannot correlate a response");
  }
  // The shape is judged with the media module's own predicates rather than a
  // second opinion written here. The descriptor itself is validated by
  // media::validate inside frame::create, which is where a frame is laid out.
  if (request.shape.width == 0U || request.shape.height == 0U) {
    return request_refused(errors::kVideoFrameShapeRefused,
                           "a request must name a non-zero shape: " +
                               std::to_string(request.shape.width) + "x" +
                               std::to_string(request.shape.height));
  }
  if (media::bytes_per_pixel(request.format) == 0U) {
    return request_refused(
        errors::kVideoFrameShapeRefused,
        "unknown pixel format: " +
            std::to_string(static_cast<std::uint32_t>(request.format)));
  }
  return result<void>::ok();
}

result<std::int64_t> ticks_for_frame(std::int64_t frame_number,
                                     media::rational_rate rate) {
  if (!media::is_valid_rate(rate)) {
    return result<std::int64_t>::err(
        detail::video_error(errors::kVideoInvalidRate,
                            "rate " + describe_rate(rate) +
                                " is not usable: both terms must be positive"));
  }
  if (frame_number < 0) {
    return result<std::int64_t>::err(detail::video_error(
        errors::kVideoInvalidFrameNumber,
        "frame number " + std::to_string(frame_number) + " is negative"));
  }
  const auto ticks = media::frames_to_ticks(frame_number, rate);
  if (!ticks.has_value()) {
    return result<std::int64_t>::err(detail::video_error(
        errors::kVideoInvalidFrameNumber,
        "frame " + std::to_string(frame_number) + " at " + describe_rate(rate) +
            " has no tick position: " + ticks.error().message));
  }
  return result<std::int64_t>::ok(ticks.value());
}

result<frame_response> make_response(const frame_request& request,
                                     std::shared_ptr<const frame> image) {
  const auto checked = validate(request);
  if (!checked.has_value()) {
    return result<frame_response>::err(checked.error());
  }
  if (image == nullptr) {
    return result<frame_response>::err(detail::video_error(
        qcore::errors::kInvalidArgument, "a response needs an image"));
  }
  if (image->format() != request.format || !(image->shape() == request.shape)) {
    return result<frame_response>::err(detail::video_error(
        errors::kVideoResponseMismatch,
        "the image is " + std::to_string(image->width()) + "x" +
            std::to_string(image->height()) + " and the request asked for " +
            std::to_string(request.shape.width) + "x" +
            std::to_string(request.shape.height)));
  }
  const auto ticks = ticks_for_frame(request.frame_number, request.rate);
  if (!ticks.has_value()) {
    return result<frame_response>::err(ticks.error());
  }
  frame_response response{};
  response.request_id = request.request_id;
  response.sequence_id = request.sequence_id;
  response.frame_number = request.frame_number;
  response.presentation_ticks = ticks.value();
  response.image = std::move(image);
  return result<frame_response>::ok(std::move(response));
}

}  // namespace qcore::video
