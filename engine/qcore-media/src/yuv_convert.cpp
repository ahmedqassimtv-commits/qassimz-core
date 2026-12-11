#include "qcore/media/yuv_convert.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>

#include "detail/error_util.hpp"
#include "qcore/media/errors.hpp"

namespace qcore::media {

namespace {

// Reference: ITU-R Recommendation BT.709-6 (Part 1, Items 3.2 & 3.4), studio
// (limited) range 8-bit quantization: Kr = 0.2126, Kg = 0.7152, Kb = 0.0722;
// Y in [16, 235] (excursion 219), Cb/Cr in [16, 240] (excursion 224, center 128).
inline constexpr double kKr = 0.2126;
inline constexpr double kKg = 0.7152;
inline constexpr double kKb = 0.0722;
inline constexpr double kCbScale = 2.0 * (1.0 - kKb);  // 1.8556
inline constexpr double kCrScale = 2.0 * (1.0 - kKr);  // 1.5748
inline constexpr double kGFromCb = (kKb * kCbScale) / kKg;
inline constexpr double kGFromCr = (kKr * kCrScale) / kKg;

struct rgb_sample {
  std::uint8_t r = 0;
  std::uint8_t g = 0;
  std::uint8_t b = 0;
};

struct ycbcr_sample {
  std::uint8_t y = 16;
  std::uint8_t cb = 128;
  std::uint8_t cr = 128;
};

struct ycbcr_float {
  double y = 0.0;
  double cb = 0.0;
  double cr = 0.0;
};

struct clamp_bounds {
  double lo = 0.0;
  double hi = 255.0;
};

[[nodiscard]] std::uint8_t round_clamp_u8(double value,
                                          clamp_bounds bounds) noexcept {
  const double clamped = std::clamp(std::round(value), bounds.lo, bounds.hi);
  return static_cast<std::uint8_t>(clamped);
}

[[nodiscard]] ycbcr_float rgb_to_ycbcr_float(rgb_sample rgb) noexcept {
  const double r = static_cast<double>(rgb.r) / 255.0;
  const double g = static_cast<double>(rgb.g) / 255.0;
  const double b = static_cast<double>(rgb.b) / 255.0;
  const double y = (kKr * r) + (kKg * g) + (kKb * b);
  const double cb = (b - y) / kCbScale;
  const double cr = (r - y) / kCrScale;
  return ycbcr_float{.y = y, .cb = cb, .cr = cr};
}

[[nodiscard]] std::uint8_t quantize_luma_limited(double y_norm) noexcept {
  return round_clamp_u8(16.0 + (219.0 * y_norm),
                        clamp_bounds{.lo = 16.0, .hi = 235.0});
}

[[nodiscard]] std::uint8_t quantize_chroma_limited(double c_norm) noexcept {
  return round_clamp_u8(128.0 + (224.0 * c_norm),
                        clamp_bounds{.lo = 16.0, .hi = 240.0});
}

[[nodiscard]] rgb_sample ycbcr_limited_to_rgb(ycbcr_sample sample) noexcept {
  // Explicit limited-range [16..235] / [16..240] to full-range [0..1] expansion.
  const double y = (static_cast<double>(sample.y) - 16.0) / 219.0;
  const double cb = (static_cast<double>(sample.cb) - 128.0) / 224.0;
  const double cr = (static_cast<double>(sample.cr) - 128.0) / 224.0;

  const double r = y + (kCrScale * cr);
  const double g = y - (kGFromCb * cb) - (kGFromCr * cr);
  const double b = y + (kCbScale * cb);
  const clamp_bounds full_u8{.lo = 0.0, .hi = 255.0};
  return rgb_sample{
      .r = round_clamp_u8(r * 255.0, full_u8),
      .g = round_clamp_u8(g * 255.0, full_u8),
      .b = round_clamp_u8(b * 255.0, full_u8),
  };
}

[[nodiscard]] bool is_yuv_format(pixel_format format) noexcept {
  return format == pixel_format::i420 || format == pixel_format::nv12 ||
         format == pixel_format::uyvy;
}

[[nodiscard]] bool buffers_overlap(const frame_desc& a, std::size_t a_bytes,
                                   const frame_desc& b,
                                   std::size_t b_bytes) noexcept {
  const auto a_begin = reinterpret_cast<std::uintptr_t>(a.data);
  const auto b_begin = reinterpret_cast<std::uintptr_t>(b.data);
  const std::uintptr_t a_end = a_begin + a_bytes;
  const std::uintptr_t b_end = b_begin + b_bytes;
  return a_begin < b_end && b_begin < a_end;
}

struct validated_pair {
  frame_layout src_layout;
  frame_layout dst_layout;
};

[[nodiscard]] result<validated_pair> validate_conversion_io(
    const conversion_io& io, bool expect_src_rgba) {
  if (io.src == nullptr || io.dst == nullptr) {
    return result<validated_pair>::err(detail::media_error(
        errors::kInvalidArgument, "conversion source or destination is null"));
  }
  const frame_desc& src = *io.src;
  const frame_desc& dst = *io.dst;

  if (expect_src_rgba) {
    if (src.format != pixel_format::rgba8) {
      return result<validated_pair>::err(detail::media_error(
          errors::kUnsupportedPixelFormat,
          "RGBA-to-YUV source format must be rgba8"));
    }
    if (!is_yuv_format(dst.format)) {
      return result<validated_pair>::err(detail::media_error(
          errors::kUnsupportedPixelFormat,
          "RGBA-to-YUV destination format must be i420, nv12, or uyvy"));
    }
  } else {
    if (!is_yuv_format(src.format)) {
      return result<validated_pair>::err(detail::media_error(
          errors::kUnsupportedPixelFormat,
          "YUV-to-RGBA source format must be i420, nv12, or uyvy"));
    }
    if (dst.format != pixel_format::rgba8) {
      return result<validated_pair>::err(detail::media_error(
          errors::kUnsupportedPixelFormat,
          "YUV-to-RGBA destination format must be rgba8"));
    }
  }

  auto src_layout_res = compute_frame_layout(frame_shape_spec{
      .format = src.format,
      .width = src.width,
      .height = src.height,
      .stride = src.stride,
  });
  if (!src_layout_res.has_value()) {
    return result<validated_pair>::err(src_layout_res.error());
  }
  auto dst_layout_res = compute_frame_layout(frame_shape_spec{
      .format = dst.format,
      .width = dst.width,
      .height = dst.height,
      .stride = dst.stride,
  });
  if (!dst_layout_res.has_value()) {
    return result<validated_pair>::err(dst_layout_res.error());
  }

  if (src.width != dst.width || src.height != dst.height) {
    return result<validated_pair>::err(detail::media_error(
        errors::kDimensionMismatch,
        "source (" + std::to_string(src.width) + "x" +
            std::to_string(src.height) + ") and destination (" +
            std::to_string(dst.width) + "x" + std::to_string(dst.height) +
            ") dimensions do not match"));
  }
  if (src.data == nullptr || dst.data == nullptr) {
    return result<validated_pair>::err(detail::media_error(
        errors::kInvalidArgument, "frame data pointer is null"));
  }
  const frame_layout src_layout = src_layout_res.value();
  const frame_layout dst_layout = dst_layout_res.value();
  if (src.data_bytes < src_layout.total_bytes) {
    return result<validated_pair>::err(detail::media_error(
        errors::kBufferTooSmall, "source buffer smaller than required bytes"));
  }
  if (dst.data_bytes < dst_layout.total_bytes) {
    return result<validated_pair>::err(detail::media_error(
        errors::kBufferTooSmall,
        "destination buffer smaller than required bytes"));
  }
  if (buffers_overlap(src, src_layout.total_bytes, dst,
                      dst_layout.total_bytes)) {
    return result<validated_pair>::err(detail::media_error(
        errors::kInvalidArgument,
        "source and destination buffers must not overlap"));
  }
  return result<validated_pair>::ok(validated_pair{
      .src_layout = src_layout,
      .dst_layout = dst_layout,
  });
}

[[nodiscard]] rgb_sample load_rgba8_pixel(const std::uint8_t* row,
                                          std::uint32_t x) noexcept {
  const std::size_t off = static_cast<std::size_t>(x) * std::size_t{4};
  return rgb_sample{.r = row[off], .g = row[off + 1], .b = row[off + 2]};
}

void store_rgba8_pixel(std::uint8_t* row, std::uint32_t x,
                       rgb_sample rgb) noexcept {
  const std::size_t off = static_cast<std::size_t>(x) * std::size_t{4};
  row[off] = rgb.r;
  row[off + 1] = rgb.g;
  row[off + 2] = rgb.b;
  row[off + 3] = 255U;
}

}  // namespace

result<void> convert_rgba8_to_yuv_bt709_limited(const conversion_io& io) {
  auto valid = validate_conversion_io(io, true);
  if (!valid.has_value()) {
    return result<void>::err(valid.error());
  }
  const frame_desc& src = *io.src;
  const frame_desc& dst = *io.dst;
  const frame_layout& dst_layout = valid.value().dst_layout;
  const std::uint32_t width = src.width;
  const std::uint32_t height = src.height;

  if (dst.format == pixel_format::uyvy) {
    for (std::uint32_t y = 0; y < height; ++y) {
      const std::uint8_t* src_row =
          src.data + (static_cast<std::size_t>(y) * src.stride);
      std::uint8_t* dst_row =
          dst.data + (static_cast<std::size_t>(y) * dst.stride);
      for (std::uint32_t x = 0; x < width; x += 2U) {
        const ycbcr_float p0 = rgb_to_ycbcr_float(load_rgba8_pixel(src_row, x));
        const ycbcr_float p1 =
            rgb_to_ycbcr_float(load_rgba8_pixel(src_row, x + 1U));
        const std::size_t out_off =
            static_cast<std::size_t>(x) * std::size_t{2};
        dst_row[out_off] = quantize_chroma_limited(0.5 * (p0.cb + p1.cb));
        dst_row[out_off + 1] = quantize_luma_limited(p0.y);
        dst_row[out_off + 2] = quantize_chroma_limited(0.5 * (p0.cr + p1.cr));
        dst_row[out_off + 3] = quantize_luma_limited(p1.y);
      }
    }
    return result<void>::ok();
  }

  // 4:2:0 (I420 or NV12): process 2x2 luma blocks with averaged chroma.
  std::uint8_t* y_plane = dst.data + dst_layout.planes[0].offset_bytes;
  const std::size_t y_stride = dst_layout.planes[0].stride;

  for (std::uint32_t by = 0; by < height; by += 2U) {
    const std::uint8_t* src_row0 =
        src.data + (static_cast<std::size_t>(by) * src.stride);
    const std::uint8_t* src_row1 =
        src.data + (static_cast<std::size_t>(by + 1U) * src.stride);
    std::uint8_t* y_row0 = y_plane + (static_cast<std::size_t>(by) * y_stride);
    std::uint8_t* y_row1 =
        y_plane + (static_cast<std::size_t>(by + 1U) * y_stride);
    const std::uint32_t cy = by / 2U;

    for (std::uint32_t bx = 0; bx < width; bx += 2U) {
      const ycbcr_float p00 =
          rgb_to_ycbcr_float(load_rgba8_pixel(src_row0, bx));
      const ycbcr_float p10 =
          rgb_to_ycbcr_float(load_rgba8_pixel(src_row0, bx + 1U));
      const ycbcr_float p01 =
          rgb_to_ycbcr_float(load_rgba8_pixel(src_row1, bx));
      const ycbcr_float p11 =
          rgb_to_ycbcr_float(load_rgba8_pixel(src_row1, bx + 1U));

      y_row0[bx] = quantize_luma_limited(p00.y);
      y_row0[bx + 1U] = quantize_luma_limited(p10.y);
      y_row1[bx] = quantize_luma_limited(p01.y);
      y_row1[bx + 1U] = quantize_luma_limited(p11.y);

      const std::uint8_t cb =
          quantize_chroma_limited(0.25 * (p00.cb + p10.cb + p01.cb + p11.cb));
      const std::uint8_t cr =
          quantize_chroma_limited(0.25 * (p00.cr + p10.cr + p01.cr + p11.cr));
      const std::uint32_t cx = bx / 2U;

      if (dst.format == pixel_format::i420) {
        std::uint8_t* u_plane = dst.data + dst_layout.planes[1].offset_bytes;
        std::uint8_t* v_plane = dst.data + dst_layout.planes[2].offset_bytes;
        const std::size_t c_stride = dst_layout.planes[1].stride;
        u_plane[(static_cast<std::size_t>(cy) * c_stride) + cx] = cb;
        v_plane[(static_cast<std::size_t>(cy) * c_stride) + cx] = cr;
      } else {
        std::uint8_t* uv_plane = dst.data + dst_layout.planes[1].offset_bytes;
        const std::size_t uv_stride = dst_layout.planes[1].stride;
        const std::size_t uv_off = (static_cast<std::size_t>(cy) * uv_stride) +
                                   (static_cast<std::size_t>(cx) * 2U);
        uv_plane[uv_off] = cb;
        uv_plane[uv_off + 1U] = cr;
      }
    }
  }
  return result<void>::ok();
}

result<void> convert_yuv_bt709_limited_to_rgba8(const conversion_io& io) {
  auto valid = validate_conversion_io(io, false);
  if (!valid.has_value()) {
    return result<void>::err(valid.error());
  }
  const frame_desc& src = *io.src;
  const frame_desc& dst = *io.dst;
  const frame_layout& src_layout = valid.value().src_layout;
  const std::uint32_t width = src.width;
  const std::uint32_t height = src.height;

  if (src.format == pixel_format::uyvy) {
    for (std::uint32_t y = 0; y < height; ++y) {
      const std::uint8_t* src_row =
          src.data + (static_cast<std::size_t>(y) * src.stride);
      std::uint8_t* dst_row =
          dst.data + (static_cast<std::size_t>(y) * dst.stride);
      for (std::uint32_t x = 0; x < width; x += 2U) {
        const std::size_t in_off = static_cast<std::size_t>(x) * std::size_t{2};
        const std::uint8_t cb = src_row[in_off];
        const std::uint8_t y0 = src_row[in_off + 1];
        const std::uint8_t cr = src_row[in_off + 2];
        const std::uint8_t y1 = src_row[in_off + 3];
        store_rgba8_pixel(
            dst_row, x,
            ycbcr_limited_to_rgb(ycbcr_sample{.y = y0, .cb = cb, .cr = cr}));
        store_rgba8_pixel(
            dst_row, x + 1U,
            ycbcr_limited_to_rgb(ycbcr_sample{.y = y1, .cb = cb, .cr = cr}));
      }
    }
    return result<void>::ok();
  }

  const std::uint8_t* y_plane = src.data + src_layout.planes[0].offset_bytes;
  const std::size_t y_stride = src_layout.planes[0].stride;

  for (std::uint32_t y = 0; y < height; ++y) {
    const std::uint8_t* y_row = y_plane + (static_cast<std::size_t>(y) * y_stride);
    std::uint8_t* dst_row =
        dst.data + (static_cast<std::size_t>(y) * dst.stride);
    const std::uint32_t cy = y / 2U;

    for (std::uint32_t x = 0; x < width; ++x) {
      const std::uint32_t cx = x / 2U;
      std::uint8_t cb = 128U;
      std::uint8_t cr = 128U;
      if (src.format == pixel_format::i420) {
        const std::uint8_t* u_plane =
            src.data + src_layout.planes[1].offset_bytes;
        const std::uint8_t* v_plane =
            src.data + src_layout.planes[2].offset_bytes;
        const std::size_t c_stride = src_layout.planes[1].stride;
        cb = u_plane[(static_cast<std::size_t>(cy) * c_stride) + cx];
        cr = v_plane[(static_cast<std::size_t>(cy) * c_stride) + cx];
      } else {
        const std::uint8_t* uv_plane =
            src.data + src_layout.planes[1].offset_bytes;
        const std::size_t uv_stride = src_layout.planes[1].stride;
        const std::size_t uv_off = (static_cast<std::size_t>(cy) * uv_stride) +
                                   (static_cast<std::size_t>(cx) * 2U);
        cb = uv_plane[uv_off];
        cr = uv_plane[uv_off + 1U];
      }
      store_rgba8_pixel(
          dst_row, x,
          ycbcr_limited_to_rgb(
              ycbcr_sample{.y = y_row[x], .cb = cb, .cr = cr}));
    }
  }
  return result<void>::ok();
}

}  // namespace qcore::media
