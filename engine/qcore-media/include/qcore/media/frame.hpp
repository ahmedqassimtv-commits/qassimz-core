// qcore::media::frame — the frame descriptor: one buffer, its shape, its pixel
// format, and a validate() that refuses a descriptor that cannot describe the
// pixels it claims (ORDER 65 item 1, Stage B).
//
// Two pixel formats in v1: 8-bit RGBA and 16-bit RGBA, little-endian channels
// in RGBA order, four channels. Nothing here allocates, decodes or converts:
// this is the shape a buffer is described by, which is what the plugin ABI in
// ORDER 65 section 3.4 hands across its boundary.
#pragma once

#include <cstddef>
#include <cstdint>

#include "qcore/media/errors.hpp"
#include "qcore/result.hpp"

namespace qcore::media {

// The v1 pixel formats. The numeric values are the ABI's format field values
// (ORDER 65 section 3.4), so a plugin and the host agree without a mapping
// table. The underlying type is one byte because two values need one byte; the
// ABI's own field is a 32-bit integer, and a caller crossing that boundary
// casts explicitly rather than making every frame descriptor carry a wider
// enum than it needs.
enum class pixel_format : std::uint8_t {
  rgba8 = 0,
  rgba16 = 1,
};

// Bytes per pixel: 4 for 8-bit RGBA, 8 for 16-bit RGBA, 0 for a value that is
// not one of the v1 formats.
[[nodiscard]] constexpr std::uint32_t bytes_per_pixel(pixel_format format) noexcept {
  switch (format) {
    case pixel_format::rgba8:
      return 4U;
    case pixel_format::rgba16:
      return 8U;
    default:
      return 0U;
  }
}

// One frame's buffer. `stride` is the byte distance from one row's first byte
// to the next row's first byte, so it is at least width times bytes per pixel
// and may be larger when a producer pads rows. `data_bytes` is the size of the
// buffer `data` points at.
struct frame_desc {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t stride = 0;
  pixel_format format = pixel_format::rgba8;
  std::uint8_t* data = nullptr;
  std::size_t data_bytes = 0;
};

// Checks that the descriptor describes a readable buffer, and returns the
// first reason it does not:
//   - width or height is zero;
//   - the format is not one of the two v1 formats;
//   - stride is smaller than width times bytes per pixel (a short stride would
//     make rows overlap), or is not a whole number of pixels;
//   - data is null;
//   - data_bytes is smaller than stride times height.
// It does not read or write the buffer.
[[nodiscard]] result<void> validate(const frame_desc& frame);

}  // namespace qcore::media
