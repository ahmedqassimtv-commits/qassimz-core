// qcore::video frame storage: allocate exactly the descriptor's layout, and
// hand that descriptor out as a view (video Stage A).
#include "qcore/video/frame.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <utility>

#include "detail/error_util.hpp"

namespace qcore::video {
namespace {

[[nodiscard]] result<frame> frame_refused(int code, std::string message) {
  return result<frame>::err(detail::video_error(code, std::move(message)));
}

[[nodiscard]] std::string describe_shape(frame_shape shape, std::uint64_t stride) {
  return std::to_string(shape.width) + "x" + std::to_string(shape.height) +
         " with stride " + std::to_string(stride);
}

}  // namespace

media::frame_desc frame::view() noexcept {
  media::frame_desc desc{};
  desc.width = shape_.width;
  desc.height = shape_.height;
  desc.stride = stride_;
  desc.format = format_;
  // The descriptor's data pointer is a byte pointer, which is what the ABI
  // hands across; the storage is std::byte because that is what an owned
  // buffer of bytes is in C++20.
  desc.data = reinterpret_cast<std::uint8_t*>(storage_.get());
  desc.data_bytes = storage_bytes_;
  return desc;
}

frame_view frame::view() const noexcept {
  frame_view desc{};
  desc.width = shape_.width;
  desc.height = shape_.height;
  desc.stride = stride_;
  desc.format = format_;
  desc.data = reinterpret_cast<const std::uint8_t*>(storage_.get());
  desc.data_bytes = storage_bytes_;
  return desc;
}

frame::frame(media::pixel_format format, frame_shape shape, std::uint32_t stride,
             std::unique_ptr<std::byte[]> storage, std::size_t storage_bytes)
    : format_(format),
      shape_(shape),
      stride_(stride),
      storage_(std::move(storage)),
      storage_bytes_(storage_bytes) {}

result<frame> frame::create(media::pixel_format format, frame_shape shape) {
  return create(format, shape, 0U);
}

result<frame> frame::create_uninitialised(media::pixel_format format,
                                          frame_shape shape) {
  return create_uninitialised(format, shape, 0U);
}

result<frame> frame::create(media::pixel_format format, frame_shape shape,
                            std::uint32_t stride) {
  auto created = build(format, shape, stride);
  if (!created.has_value()) {
    return created;
  }
  frame made = std::move(created).take_value();
  // The zero fill is what separates this path from create_uninitialised: a
  // frame nobody has written yet reads as zero, which a test pins.
  std::memset(made.storage_.get(), 0, made.storage_bytes_);
  return result<frame>::ok(std::move(made));
}

result<frame> frame::create_uninitialised(media::pixel_format format,
                                          frame_shape shape,
                                          std::uint32_t stride) {
  return build(format, shape, stride);
}

result<frame> frame::build(media::pixel_format format, frame_shape shape,
                           std::uint32_t stride) {
  const auto pixel_bytes = static_cast<std::uint64_t>(media::bytes_per_pixel(format));
  const std::uint64_t row_bytes = static_cast<std::uint64_t>(shape.width) * pixel_bytes;
  const std::uint64_t row_stride = stride == 0U ? row_bytes : static_cast<std::uint64_t>(stride);
  const auto cap = static_cast<std::uint64_t>(kMaxFrameBytes);
  // The byte count is settled before anything is allocated, and the division
  // is the overflow check: a width that large is refused as too large rather
  // than wrapping into a small buffer or reaching the allocator.
  if (row_stride != 0U && static_cast<std::uint64_t>(shape.height) > cap / row_stride) {
    return frame_refused(errors::kVideoFrameTooLarge,
                         describe_shape(shape, row_stride) +
                             " is more than the " + std::to_string(kMaxFrameBytes) +
                             "-byte cap for one frame");
  }
  if (row_stride > static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max())) {
    return frame_refused(errors::kVideoFrameShapeRefused,
                         "a stride of " + std::to_string(row_stride) +
                             " does not fit the descriptor's 32-bit stride field");
  }
  const auto total = static_cast<std::size_t>(row_stride * static_cast<std::uint64_t>(shape.height));
  // make_unique_for_overwrite allocates without initialising, which is the
  // whole point: the zero fill belongs to create(), and a decoder that writes
  // every byte must not pay for it.
  auto storage = std::make_unique_for_overwrite<std::byte[]>(total);
  media::frame_desc desc{};
  desc.width = shape.width;
  desc.height = shape.height;
  desc.stride = static_cast<std::uint32_t>(row_stride);
  desc.format = format;
  desc.data = reinterpret_cast<std::uint8_t*>(storage.get());
  desc.data_bytes = total;
  // One shape authority: qcore::media::validate. A zero dimension, an unknown
  // format, a stride shorter than a row or not a whole number of pixels are
  // all its answers, and its message says which field was wrong.
  const auto checked = media::validate(desc);
  if (!checked.has_value()) {
    return frame_refused(errors::kVideoFrameShapeRefused, checked.error().message);
  }
  frame created{format, shape, static_cast<std::uint32_t>(row_stride),
                std::move(storage), total};
  return result<frame>::ok(std::move(created));
}

}  // namespace qcore::video
