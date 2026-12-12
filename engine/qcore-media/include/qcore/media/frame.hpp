// qcore::media::frame — pixel format descriptors, plane layouts, and frame
// validation (ORDER 65 item 1 + YUV pixel formats).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "qcore/result.hpp"

namespace qcore::media {

inline constexpr std::size_t kMaxPlanes = 3;

enum class pixel_format : std::uint8_t {
  rgba8 = 0,
  rgba16 = 1,
  i420 = 2,  // Planar 4:2:0 Y, U, V (8-bit per component)
  nv12 = 3,  // Semi-planar 4:2:0 Y, interleaved UV (8-bit per component)
  uyvy = 4,  // Packed 4:2:2 U0 Y0 V0 Y1 (4 bytes per 2-pixel macropixel)
};

[[nodiscard]] constexpr bool is_known_format(pixel_format format) noexcept {
  switch (format) {
    case pixel_format::rgba8:
    case pixel_format::rgba16:
    case pixel_format::i420:
    case pixel_format::nv12:
    case pixel_format::uyvy:
      return true;
  }
  return false;
}

// Whole bytes per pixel for packed formats that have a fixed per-pixel stride
// (rgba8 = 4, rgba16 = 8, uyvy = 2). Planar 4:2:0 formats (i420, nv12) and
// unknown formats return 0 because chroma is subsampled across 2x2 blocks.
[[nodiscard]] constexpr std::uint32_t bytes_per_pixel(
    pixel_format format) noexcept {
  switch (format) {
    case pixel_format::rgba8:
      return 4U;
    case pixel_format::rgba16:
      return 8U;
    case pixel_format::uyvy:
      return 2U;
    case pixel_format::i420:
    case pixel_format::nv12:
      return 0U;
  }
  return 0U;
}

[[nodiscard]] constexpr std::uint32_t plane_count(
    pixel_format format) noexcept {
  switch (format) {
    case pixel_format::rgba8:
    case pixel_format::rgba16:
    case pixel_format::uyvy:
      return 1U;
    case pixel_format::nv12:
      return 2U;
    case pixel_format::i420:
      return 3U;
  }
  return 0U;
}

[[nodiscard]] constexpr std::string_view plane_name(
    pixel_format format, std::uint32_t plane_index) noexcept {
  switch (format) {
    case pixel_format::rgba8:
    case pixel_format::rgba16:
      return plane_index == 0U ? std::string_view{"RGBA"} : std::string_view{};
    case pixel_format::i420:
      if (plane_index == 0U) {
        return "Y";
      }
      if (plane_index == 1U) {
        return "U";
      }
      if (plane_index == 2U) {
        return "V";
      }
      return {};
    case pixel_format::nv12:
      if (plane_index == 0U) {
        return "Y";
      }
      if (plane_index == 1U) {
        return "UV";
      }
      return {};
    case pixel_format::uyvy:
      return plane_index == 0U ? std::string_view{"UYVY"} : std::string_view{};
  }
  return {};
}

struct frame_shape_spec {
  pixel_format format = pixel_format::rgba8;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t stride = 0;
};

struct plane_layout {
  std::string_view name;
  std::uint32_t width_bytes = 0;
  std::uint32_t height = 0;
  std::uint32_t stride = 0;
  std::uint32_t alignment = 1;
  std::size_t offset_bytes = 0;
  std::size_t size_bytes = 0;
};

struct frame_layout {
  pixel_format format = pixel_format::rgba8;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t count = 0;
  std::array<plane_layout, kMaxPlanes> planes{};
  std::size_t total_bytes = 0;
};

struct frame_desc {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t stride = 0;
  pixel_format format = pixel_format::rgba8;
  std::uint8_t* data = nullptr;
  std::size_t data_bytes = 0;
};

// Computes exact per-plane offsets, strides, and total byte size for a
// contiguous frame buffer. Rejects zero dimensions, odd dimensions required
// to be even by subsampling, undersized strides, misaligned strides, and
// integer overflow using named errors in qcore::media::errors.
[[nodiscard]] result<frame_layout> compute_frame_layout(
    const frame_shape_spec& spec);

[[nodiscard]] result<std::size_t> frame_size_bytes(
    const frame_shape_spec& spec);

[[nodiscard]] result<void> validate(const frame_desc& frame);

}  // namespace qcore::media
