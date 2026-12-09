// qcore::media frame descriptor validation (ORDER 65 item 1, Stage B).
#include "qcore/media/frame.hpp"

#include <cstdint>
#include <limits>
#include <string>
#include <utility>

#include "detail/error_util.hpp"

namespace qcore::media {
namespace {

[[nodiscard]] result<void> frame_refused(int code, std::string message) {
  return result<void>::err(detail::media_error(code, std::move(message)));
}

}  // namespace

result<void> validate(const frame_desc& frame) {
  if (frame.width == 0U || frame.height == 0U) {
    return frame_refused(errors::kInvalidArgument,
                         "frame width and height must be non-zero: " +
                             std::to_string(frame.width) + "x" +
                             std::to_string(frame.height));
  }
  const std::uint32_t pixel_bytes = bytes_per_pixel(frame.format);
  if (pixel_bytes == 0U) {
    return frame_refused(
        errors::kUnsupported,
        "unknown pixel format: " +
            std::to_string(static_cast<std::uint32_t>(frame.format)));
  }
  // A stride smaller than one row would make consecutive rows overlap, which
  // is the one descriptor defect a caller cannot see from the numbers alone.
  const std::uint64_t row_bytes =
      static_cast<std::uint64_t>(frame.width) * pixel_bytes;
  if (static_cast<std::uint64_t>(frame.stride) < row_bytes) {
    return frame_refused(errors::kInvalidArgument,
                         "stride " + std::to_string(frame.stride) +
                             " is smaller than width times pixel size " +
                             std::to_string(row_bytes) + " (" +
                             std::to_string(frame.width) + " pixels of " +
                             std::to_string(pixel_bytes) + " bytes)");
  }
  if (frame.stride % pixel_bytes != 0U) {
    return frame_refused(errors::kInvalidArgument,
                         "stride " + std::to_string(frame.stride) +
                             " is not a whole number of " +
                             std::to_string(pixel_bytes) + "-byte pixels");
  }
  if (frame.data == nullptr) {
    return frame_refused(errors::kInvalidArgument,
                         "frame data is null: " + std::to_string(frame.width) +
                             "x" + std::to_string(frame.height));
  }
  const std::uint64_t max_bytes =
      static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max());
  if (static_cast<std::uint64_t>(frame.stride) >
      max_bytes / static_cast<std::uint64_t>(frame.height)) {
    return frame_refused(errors::kInvalidArgument,
                         "frame size overflows: stride " +
                             std::to_string(frame.stride) + " x height " +
                             std::to_string(frame.height));
  }
  const std::uint64_t required =
      static_cast<std::uint64_t>(frame.stride) * frame.height;
  if (static_cast<std::uint64_t>(frame.data_bytes) < required) {
    return frame_refused(errors::kInvalidArgument,
                         "data_bytes " + std::to_string(frame.data_bytes) +
                             " is smaller than stride times height " +
                             std::to_string(required));
  }
  return result<void>::ok();
}

}  // namespace qcore::media
