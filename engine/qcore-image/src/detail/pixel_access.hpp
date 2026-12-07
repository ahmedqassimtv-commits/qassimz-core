// Internal pixel access helpers shared by pixel.cpp (format
// conversion) and colour.cpp (the six-step transform). Not a public
// header: consumers include qcore/image/pixel.hpp and
// qcore/image/colour.hpp only.
//
// 16-bit and float channels are stored little-endian in the buffer,
// read and written byte-wise so the portable code never depends on
// host endianness or alignment. Unorm rounding is round-half-up
// computed exactly in 64-bit integers: (2*n + d) / (2*d). The common
// (n + d/2) / d form is wrong when the remainder is exactly d/2 - 0.5,
// which 65535 denominators reach.
#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#include "qcore/image/pixel.hpp"

namespace qcore::image::detail {

inline std::uint32_t read_u16_le(std::span<const std::byte> bytes,
                                 std::size_t offset) noexcept {
  const std::uint32_t low = std::to_integer<std::uint32_t>(bytes[offset]);
  const std::uint32_t high =
      std::to_integer<std::uint32_t>(bytes[offset + 1]);
  return low | (high << 8U);
}

// Offset and value travel together so a call site cannot swap them
// (bugprone-easily-swappable-parameters).
struct u16_write {
  std::size_t offset = 0;
  std::uint32_t value = 0;
};

inline void write_u16_le(std::span<std::byte> bytes,
                         u16_write write) noexcept {
  bytes[write.offset] = static_cast<std::byte>(write.value & 0xFFU);
  bytes[write.offset + 1] =
      static_cast<std::byte>((write.value >> 8U) & 0xFFU);
}

inline float read_f32_le(std::span<const std::byte> bytes,
                         std::size_t offset) noexcept {
  std::uint32_t bits = std::to_integer<std::uint32_t>(bytes[offset]);
  bits |= std::to_integer<std::uint32_t>(bytes[offset + 1]) << 8U;
  bits |= std::to_integer<std::uint32_t>(bytes[offset + 2]) << 16U;
  bits |= std::to_integer<std::uint32_t>(bytes[offset + 3]) << 24U;
  return std::bit_cast<float>(bits);
}

struct f32_write {
  std::size_t offset = 0;
  float value = 0.0F;
};

inline void write_f32_le(std::span<std::byte> bytes,
                         f32_write write) noexcept {
  const std::uint32_t bits = std::bit_cast<std::uint32_t>(write.value);
  bytes[write.offset] = static_cast<std::byte>(bits & 0xFFU);
  bytes[write.offset + 1] = static_cast<std::byte>((bits >> 8U) & 0xFFU);
  bytes[write.offset + 2] =
      static_cast<std::byte>((bits >> 16U) & 0xFFU);
  bytes[write.offset + 3] =
      static_cast<std::byte>((bits >> 24U) & 0xFFU);
}

inline std::uint32_t max_for(channel_kind kind) noexcept {
  return kind == channel_kind::unorm8 ? 255U : 65535U;
}

inline std::uint32_t premultiply_unorm(std::uint32_t colour,
                                       std::uint32_t alpha,
                                       std::uint32_t max_value) noexcept {
  const std::uint64_t numerator =
      2ULL * static_cast<std::uint64_t>(colour) *
          static_cast<std::uint64_t>(alpha) +
      static_cast<std::uint64_t>(max_value);
  const std::uint64_t denominator =
      2ULL * static_cast<std::uint64_t>(max_value);
  return static_cast<std::uint32_t>(numerator / denominator);
}

inline std::uint32_t unpremultiply_unorm(std::uint32_t colour,
                                         std::uint32_t alpha,
                                         std::uint32_t max_value) noexcept {
  if (alpha == 0) {
    return 0;
  }
  const std::uint64_t numerator =
      2ULL * static_cast<std::uint64_t>(colour) *
          static_cast<std::uint64_t>(max_value) +
      static_cast<std::uint64_t>(alpha);
  const std::uint64_t denominator =
      2ULL * static_cast<std::uint64_t>(alpha);
  const std::uint64_t value = numerator / denominator;
  return static_cast<std::uint32_t>(
      std::min<std::uint64_t>(value, max_value));
}

// One straight-alpha pixel at a unorm depth. Gray sources read as
// r = g = b = gray with full alpha.
struct unorm_pixel {
  std::uint32_t r = 0;
  std::uint32_t g = 0;
  std::uint32_t b = 0;
  std::uint32_t a = 0;
};

inline unorm_pixel read_unorm_pixel(std::span<const std::byte> bytes,
                                    pixel_format format,
                                    std::size_t pixel_index) noexcept {
  const std::size_t offset =
      pixel_index * static_cast<std::size_t>(bytes_per_pixel(format));
  unorm_pixel pixel{};
  if (format == pixel_format::gray8_unorm) {
    const std::uint32_t gray =
        std::to_integer<std::uint32_t>(bytes[offset]);
    pixel = unorm_pixel{gray, gray, gray, 255U};
    return pixel;
  }
  if (format == pixel_format::gray16_unorm) {
    const std::uint32_t gray = read_u16_le(bytes, offset);
    pixel = unorm_pixel{gray, gray, gray, 65535U};
    return pixel;
  }
  if (channel_kind_of(format) == channel_kind::unorm8) {
    pixel.r = std::to_integer<std::uint32_t>(bytes[offset]);
    pixel.g = std::to_integer<std::uint32_t>(bytes[offset + 1]);
    pixel.b = std::to_integer<std::uint32_t>(bytes[offset + 2]);
    pixel.a = std::to_integer<std::uint32_t>(bytes[offset + 3]);
  } else {
    pixel.r = read_u16_le(bytes, offset);
    pixel.g = read_u16_le(bytes, offset + 2);
    pixel.b = read_u16_le(bytes, offset + 4);
    pixel.a = read_u16_le(bytes, offset + 6);
  }
  if (is_premultiplied(format)) {
    const std::uint32_t max_value = max_for(channel_kind_of(format));
    pixel.r = unpremultiply_unorm(pixel.r, pixel.a, max_value);
    pixel.g = unpremultiply_unorm(pixel.g, pixel.a, max_value);
    pixel.b = unpremultiply_unorm(pixel.b, pixel.a, max_value);
  }
  return pixel;
}

inline void write_unorm_pixel(std::span<std::byte> bytes,
                              pixel_format format,
                              std::size_t pixel_index,
                              unorm_pixel pixel) noexcept {
  const std::size_t offset =
      pixel_index * static_cast<std::size_t>(bytes_per_pixel(format));
  if (format == pixel_format::gray8_unorm) {
    bytes[offset] = static_cast<std::byte>(pixel.r);
    return;
  }
  if (format == pixel_format::gray16_unorm) {
    write_u16_le(bytes, u16_write{offset, pixel.r});
    return;
  }
  if (channel_kind_of(format) == channel_kind::unorm8) {
    bytes[offset] = static_cast<std::byte>(pixel.r);
    bytes[offset + 1] = static_cast<std::byte>(pixel.g);
    bytes[offset + 2] = static_cast<std::byte>(pixel.b);
    bytes[offset + 3] = static_cast<std::byte>(pixel.a);
  } else {
    write_u16_le(bytes, u16_write{offset, pixel.r});
    write_u16_le(bytes, u16_write{offset + 2, pixel.g});
    write_u16_le(bytes, u16_write{offset + 4, pixel.b});
    write_u16_le(bytes, u16_write{offset + 6, pixel.a});
  }
}

inline double clamp01(double value) noexcept {
  if (!std::isfinite(value)) {
    return 0.0;
  }
  return std::clamp(value, 0.0, 1.0);
}

// One straight-alpha pixel with normalized encoded channels. This is
// step 1 of the colour pipeline (unpremultiply) plus normalization;
// colour conversion and float format conversion both start here.
struct straight_pixel {
  double r = 0.0;
  double g = 0.0;
  double b = 0.0;
  double a = 0.0;
};

inline straight_pixel read_straight_pixel(const pixel_buffer& source,
                                          std::size_t pixel_index) noexcept {
  const pixel_format format = source.format();
  const std::span<const std::byte> bytes = source.bytes();
  if (channel_kind_of(format) == channel_kind::float32) {
    const std::size_t offset = pixel_index * 16U;
    const double alpha =
        clamp01(static_cast<double>(read_f32_le(bytes, offset + 12)));
    straight_pixel pixel{};
    pixel.a = alpha;
    if (alpha > 0.0) {
      pixel.r = clamp01(static_cast<double>(read_f32_le(bytes, offset)) /
                        alpha);
      pixel.g =
          clamp01(static_cast<double>(read_f32_le(bytes, offset + 4)) /
                  alpha);
      pixel.b =
          clamp01(static_cast<double>(read_f32_le(bytes, offset + 8)) /
                  alpha);
    }
    return pixel;
  }
  const unorm_pixel unorm = read_unorm_pixel(bytes, format, pixel_index);
  const double max_value =
      static_cast<double>(max_for(channel_kind_of(format)));
  return straight_pixel{static_cast<double>(unorm.r) / max_value,
                        static_cast<double>(unorm.g) / max_value,
                        static_cast<double>(unorm.b) / max_value,
                        static_cast<double>(unorm.a) / max_value};
}

// Quantizes a normalized value into a unorm channel with rounding.
// Out-of-range and non-finite values clamp through clamp01.
inline std::uint32_t quantize_unorm(double value,
                                    channel_kind to) noexcept {
  const double max_value = static_cast<double>(max_for(to));
  return static_cast<std::uint32_t>(
      std::floor(clamp01(value) * max_value + 0.5));
}

}  // namespace qcore::image::detail
