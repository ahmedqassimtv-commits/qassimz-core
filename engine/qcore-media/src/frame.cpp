#include "qcore/media/frame.hpp"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

#include "detail/error_util.hpp"
#include "qcore/media/errors.hpp"

namespace qcore::media {

namespace {

struct size_pair {
  std::size_t lhs;
  std::size_t rhs;
};

bool checked_mul_size(size_pair pair, std::size_t& out) noexcept {
  if (pair.lhs == 0 || pair.rhs == 0) {
    out = 0;
    return true;
  }
  if (pair.lhs > std::numeric_limits<std::size_t>::max() / pair.rhs) {
    return false;
  }
  out = pair.lhs * pair.rhs;
  return true;
}

bool checked_add_size(size_pair pair, std::size_t& out) noexcept {
  if (pair.lhs > std::numeric_limits<std::size_t>::max() - pair.rhs) {
    return false;
  }
  out = pair.lhs + pair.rhs;
  return true;
}

result<void> validate_packed_rgba(const frame_desc& frame) {
  if (frame.width == 0U || frame.height == 0U) {
    return result<void>::err(
        detail::media_error(errors::kInvalidArgument,
                    "frame dimensions must be non-zero"));
  }
  const std::uint32_t pixel_bytes = bytes_per_pixel(frame.format);
  const std::size_t min_row_bytes =
      static_cast<std::size_t>(frame.width) *
      static_cast<std::size_t>(pixel_bytes);
  if (static_cast<std::size_t>(frame.stride) < min_row_bytes) {
    return result<void>::err(detail::media_error(
        errors::kInvalidArgument,
        "stride " + std::to_string(frame.stride) +
            " is smaller than width times pixel size (" +
            std::to_string(min_row_bytes) + ")"));
  }
  if ((frame.stride % pixel_bytes) != 0U) {
    return result<void>::err(detail::media_error(
        errors::kInvalidArgument,
        "stride " + std::to_string(frame.stride) +
            " is not a whole number of pixels"));
  }
  if (frame.data == nullptr) {
    return result<void>::err(
        detail::media_error(errors::kInvalidArgument, "frame data pointer is null"));
  }
  std::size_t required_bytes = 0;
  if (!checked_mul_size(size_pair{.lhs = static_cast<std::size_t>(frame.stride), .rhs = static_cast<std::size_t>(frame.height)}, required_bytes)) {
    return result<void>::err(
        detail::media_error(errors::kInvalidArgument, "frame byte size overflows"));
  }
  if (frame.data_bytes < required_bytes) {
    return result<void>::err(detail::media_error(
        errors::kInvalidArgument,
        "data_bytes " + std::to_string(frame.data_bytes) +
            " is smaller than required " + std::to_string(required_bytes)));
  }
  return result<void>::ok();
}

}  // namespace

result<frame_layout> compute_frame_layout(const frame_shape_spec& spec) {
  if (!is_known_format(spec.format)) {
    return result<frame_layout>::err(detail::media_error(
        errors::kUnsupportedPixelFormat,
        "unknown pixel format " +
            std::to_string(static_cast<unsigned int>(spec.format))));
  }
  if (spec.width == 0U || spec.height == 0U) {
    return result<frame_layout>::err(detail::media_error(
        errors::kInvalidDimensions, "frame dimensions must be non-zero"));
  }

  frame_layout layout{};
  layout.format = spec.format;
  layout.width = spec.width;
  layout.height = spec.height;
  layout.count = plane_count(spec.format);

  if (spec.format == pixel_format::rgba8 ||
      spec.format == pixel_format::rgba16) {
    const std::uint32_t bpp = bytes_per_pixel(spec.format);
    std::size_t min_row = 0;
    if (!checked_mul_size(size_pair{.lhs = static_cast<std::size_t>(spec.width), .rhs = static_cast<std::size_t>(bpp)}, min_row) ||
        min_row > std::numeric_limits<std::uint32_t>::max()) {
      return result<frame_layout>::err(detail::media_error(
          errors::kInvalidDimensions, "packed RGBA row size overflows"));
    }
    if (static_cast<std::size_t>(spec.stride) < min_row) {
      return result<frame_layout>::err(detail::media_error(
          errors::kStrideTooSmall,
          "stride " + std::to_string(spec.stride) +
              " is smaller than minimum row bytes " + std::to_string(min_row)));
    }
    if ((spec.stride % bpp) != 0U) {
      return result<frame_layout>::err(detail::media_error(
          errors::kStrideMisaligned,
          "stride " + std::to_string(spec.stride) +
              " is not aligned to " + std::to_string(bpp) + " bytes"));
    }
    std::size_t plane_bytes = 0;
    if (!checked_mul_size(size_pair{.lhs = static_cast<std::size_t>(spec.stride), .rhs = static_cast<std::size_t>(spec.height)}, plane_bytes)) {
      return result<frame_layout>::err(detail::media_error(
          errors::kBufferTooSmall, "frame byte size overflows size_t"));
    }
    layout.planes[0] = plane_layout{
        .name = plane_name(spec.format, 0U),
        .width_bytes = static_cast<std::uint32_t>(min_row),
        .height = spec.height,
        .stride = spec.stride,
        .alignment = bpp,
        .offset_bytes = 0,
        .size_bytes = plane_bytes,
    };
    layout.total_bytes = plane_bytes;
    return result<frame_layout>::ok(layout);
  }

  if (spec.format == pixel_format::uyvy) {
    if ((spec.width % 2U) != 0U) {
      return result<frame_layout>::err(detail::media_error(
          errors::kOddDimensionsNotAllowed,
          "UYVY requires an even width, got " + std::to_string(spec.width)));
    }
    std::size_t min_row = 0;
    if (!checked_mul_size(size_pair{.lhs = static_cast<std::size_t>(spec.width), .rhs = std::size_t{2}}, min_row) ||
        min_row > std::numeric_limits<std::uint32_t>::max()) {
      return result<frame_layout>::err(detail::media_error(
          errors::kInvalidDimensions, "UYVY row size overflows"));
    }
    if (static_cast<std::size_t>(spec.stride) < min_row) {
      return result<frame_layout>::err(detail::media_error(
          errors::kStrideTooSmall,
          "UYVY stride " + std::to_string(spec.stride) +
              " is smaller than minimum row bytes " + std::to_string(min_row)));
    }
    // Each UYVY macropixel is 4 bytes (U0 Y0 V0 Y1).
    constexpr std::uint32_t kUyvyAlignment = 4U;
    if ((spec.stride % kUyvyAlignment) != 0U) {
      return result<frame_layout>::err(detail::media_error(
          errors::kStrideMisaligned,
          "UYVY stride " + std::to_string(spec.stride) +
              " must be a multiple of 4 bytes"));
    }
    std::size_t plane_bytes = 0;
    if (!checked_mul_size(size_pair{.lhs = static_cast<std::size_t>(spec.stride), .rhs = static_cast<std::size_t>(spec.height)}, plane_bytes)) {
      return result<frame_layout>::err(detail::media_error(
          errors::kBufferTooSmall, "UYVY frame byte size overflows size_t"));
    }
    layout.planes[0] = plane_layout{
        .name = plane_name(spec.format, 0U),
        .width_bytes = static_cast<std::uint32_t>(min_row),
        .height = spec.height,
        .stride = spec.stride,
        .alignment = kUyvyAlignment,
        .offset_bytes = 0,
        .size_bytes = plane_bytes,
    };
    layout.total_bytes = plane_bytes;
    return result<frame_layout>::ok(layout);
  }

  // 4:2:0 formats (I420 and NV12) require both even width and even height.
  if ((spec.width % 2U) != 0U || (spec.height % 2U) != 0U) {
    return result<frame_layout>::err(detail::media_error(
        errors::kOddDimensionsNotAllowed,
        "4:2:0 YUV requires even width and height, got " +
            std::to_string(spec.width) + "x" + std::to_string(spec.height)));
  }
  if (spec.stride < spec.width) {
    return result<frame_layout>::err(detail::media_error(
        errors::kStrideTooSmall,
        "luma stride " + std::to_string(spec.stride) +
            " is smaller than width " + std::to_string(spec.width)));
  }
  constexpr std::uint32_t kYuv420StrideAlignment = 2U;
  if ((spec.stride % kYuv420StrideAlignment) != 0U) {
    return result<frame_layout>::err(detail::media_error(
        errors::kStrideMisaligned,
        "4:2:0 luma stride " + std::to_string(spec.stride) +
            " must be a multiple of 2 bytes"));
  }

  std::size_t y_bytes = 0;
  if (!checked_mul_size(size_pair{.lhs = static_cast<std::size_t>(spec.stride), .rhs = static_cast<std::size_t>(spec.height)}, y_bytes)) {
    return result<frame_layout>::err(detail::media_error(
        errors::kBufferTooSmall, "luma plane byte size overflows size_t"));
  }
  const std::uint32_t chroma_height = spec.height / 2U;

  layout.planes[0] = plane_layout{
      .name = plane_name(spec.format, 0U),
      .width_bytes = spec.width,
      .height = spec.height,
      .stride = spec.stride,
      .alignment = kYuv420StrideAlignment,
      .offset_bytes = 0,
      .size_bytes = y_bytes,
  };

  if (spec.format == pixel_format::nv12) {
    std::size_t uv_bytes = 0;
    std::size_t total_bytes = 0;
    if (!checked_mul_size(size_pair{.lhs = static_cast<std::size_t>(spec.stride), .rhs = static_cast<std::size_t>(chroma_height)}, uv_bytes) ||
        !checked_add_size(size_pair{.lhs = y_bytes, .rhs = uv_bytes}, total_bytes)) {
      return result<frame_layout>::err(detail::media_error(
          errors::kBufferTooSmall, "NV12 frame byte size overflows size_t"));
    }
    layout.planes[1] = plane_layout{
        .name = plane_name(spec.format, 1U),
        .width_bytes = spec.width,
        .height = chroma_height,
        .stride = spec.stride,
        .alignment = kYuv420StrideAlignment,
        .offset_bytes = y_bytes,
        .size_bytes = uv_bytes,
    };
    layout.total_bytes = total_bytes;
    return result<frame_layout>::ok(layout);
  }

  // I420: Y followed by U (stride/2, height/2) and V (stride/2, height/2).
  const std::uint32_t chroma_stride = spec.stride / 2U;
  const std::uint32_t chroma_width = spec.width / 2U;
  std::size_t chroma_plane_bytes = 0;
  std::size_t y_plus_u = 0;
  std::size_t total_bytes = 0;
  if (!checked_mul_size(size_pair{.lhs = static_cast<std::size_t>(chroma_stride), .rhs = static_cast<std::size_t>(chroma_height)}, chroma_plane_bytes) ||
      !checked_add_size(size_pair{.lhs = y_bytes, .rhs = chroma_plane_bytes}, y_plus_u) ||
      !checked_add_size(size_pair{.lhs = y_plus_u, .rhs = chroma_plane_bytes}, total_bytes)) {
    return result<frame_layout>::err(detail::media_error(
        errors::kBufferTooSmall, "I420 frame byte size overflows size_t"));
  }
  layout.planes[1] = plane_layout{
      .name = plane_name(spec.format, 1U),
      .width_bytes = chroma_width,
      .height = chroma_height,
      .stride = chroma_stride,
      .alignment = 1U,
      .offset_bytes = y_bytes,
      .size_bytes = chroma_plane_bytes,
  };
  layout.planes[2] = plane_layout{
      .name = plane_name(spec.format, 2U),
      .width_bytes = chroma_width,
      .height = chroma_height,
      .stride = chroma_stride,
      .alignment = 1U,
      .offset_bytes = y_plus_u,
      .size_bytes = chroma_plane_bytes,
  };
  layout.total_bytes = total_bytes;
  return result<frame_layout>::ok(layout);
}

result<std::size_t> frame_size_bytes(const frame_shape_spec& spec) {
  auto layout = compute_frame_layout(spec);
  if (!layout.has_value()) {
    return result<std::size_t>::err(layout.error());
  }
  return result<std::size_t>::ok(layout.value().total_bytes);
}

result<void> validate(const frame_desc& frame) {
  if (!is_known_format(frame.format)) {
    return result<void>::err(detail::media_error(
        errors::kUnsupported,
        "unknown pixel format " +
            std::to_string(static_cast<unsigned int>(frame.format))));
  }
  if (frame.format == pixel_format::rgba8 ||
      frame.format == pixel_format::rgba16) {
    return validate_packed_rgba(frame);
  }

  auto layout = compute_frame_layout(frame_shape_spec{
      .format = frame.format,
      .width = frame.width,
      .height = frame.height,
      .stride = frame.stride,
  });
  if (!layout.has_value()) {
    return result<void>::err(layout.error());
  }
  if (frame.data == nullptr) {
    return result<void>::err(
        detail::media_error(errors::kInvalidArgument, "frame data pointer is null"));
  }
  if (frame.data_bytes < layout.value().total_bytes) {
    return result<void>::err(detail::media_error(
        errors::kBufferTooSmall,
        "data_bytes " + std::to_string(frame.data_bytes) +
            " is smaller than required " +
            std::to_string(layout.value().total_bytes)));
  }
  return result<void>::ok();
}

}  // namespace qcore::media
