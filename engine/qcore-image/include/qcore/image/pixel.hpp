// qcore::image — pixel formats, owning buffers, and format conversion
// (ORDER 55 Part 2, rule 33 and rule 34). Pure C++20: no platform
// headers, no exceptions across the API; failure is qcore::result.
//
// The format set is closed for version 1: exactly the seven formats in
// pixel_format, no others. There is no implicit conversion between
// them; convert() is the one named call, it returns
// result<pixel_buffer>, and it can fail.
//
// Canonical formats (rule 34): the working format is
// rgba16_unorm_premul and the display format is rgba8_unorm_premul.
// An edit pipeline works in 16 bits and converts once at the end.
//
// Conversion semantics, fixed so test vectors are meaningful:
//   1. The source pixel is read as straight (non-premultiplied) colour
//      in the source depth: a premultiplied source is unpremultiplied
//      in its own depth first. Unpremultiplying a pixel whose colour
//      exceeds its alpha clamps to full scale; alpha 0 yields colour 0.
//   2. Straight channels are depth-converted. 8-to-16 scaling is exact
//      (v * 257). 16-to-8 uses rounding, never truncation:
//      (v * 255 + 32767) / 65535. Float channels clamp to [0, 1]; a
//      non-finite float channel reads as 0.
//   3. A premultiplied destination is premultiplied in its own depth:
//      (c * a + max / 2) / max with max 255 or 65535.
//   4. A gray destination takes the Rec. 709 luma of the straight
//      colour (0.2126, 0.7152, 0.0722), rounded; alpha is dropped. A
//      gray source reads as r = g = b = gray, alpha = full.
//   5. Converting a buffer to its own format copies the bytes
//      bit-exactly, including malformed premultiplied pixels and float
//      payloads: no unpremultiply/repremultiply round trip happens.
//
// Dithering (rule 34): off by default. convert_options::dither turns on
// a deterministic 4x4 Bayer ordered dither for reductions to 8 bits
// (16-to-8 and float-to-8), for callers rendering gradients. It never
// applies to the canonical 16-bit working format.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include "qcore/result.hpp"

namespace qcore::image {

// Fixed uint8_t base (performance-enum-size): seven formats fit in one
// byte; the default int base would waste three bytes per stored value.
enum class pixel_format : std::uint8_t {
  rgba8_unorm_premul,
  rgba8_unorm_straight,
  rgba16_unorm_premul,
  rgba16_unorm_straight,
  rgba32_float_premul,
  gray8_unorm,
  gray16_unorm,
};

enum class channel_kind : std::uint8_t { unorm8, unorm16, float32 };

// Width and height travel together so a call site cannot swap them
// (bugprone-easily-swappable-parameters).
struct image_dimensions {
  std::uint32_t width = 0;
  std::uint32_t height = 0;

  bool operator==(const image_dimensions& other) const = default;
};

// Format facts. Defined out of line in pixel.cpp, not constexpr in the
// header: a constant-foldable comparison in a test would trip MSVC
// /analyze C6326 (docs/MUSE_STANDING_RULES.md entry 1).
std::uint32_t channels(pixel_format format) noexcept;
std::uint32_t bytes_per_pixel(pixel_format format) noexcept;
channel_kind channel_kind_of(pixel_format format) noexcept;
bool is_premultiplied(pixel_format format) noexcept;
bool has_alpha(pixel_format format) noexcept;
std::string_view format_name(pixel_format format) noexcept;

// The canonical formats of rule 34.
inline constexpr pixel_format kWorkingFormat =
    pixel_format::rgba16_unorm_premul;
inline constexpr pixel_format kDisplayFormat =
    pixel_format::rgba8_unorm_premul;

// An owning, tightly packed pixel buffer: row stride is
// width * bytes_per_pixel, no padding in version 1. Construction
// validates the dimensions and the byte count with checked arithmetic
// before any allocation; a failed construction is a named error, never
// a half-built buffer.
class pixel_buffer {
 public:
  // Zero-filled buffer of the given format and dimensions.
  static result<pixel_buffer> create(pixel_format format,
                                     image_dimensions dimensions);

  // Copies `bytes` into a new buffer. The span size must equal
  // width * height * bytes_per_pixel(format) exactly.
  static result<pixel_buffer> from_bytes(pixel_format format,
                                         image_dimensions dimensions,
                                         std::span<const std::byte> bytes);

  pixel_format format() const noexcept { return format_; }
  image_dimensions dimensions() const noexcept { return dimensions_; }
  std::uint32_t width() const noexcept { return dimensions_.width; }
  std::uint32_t height() const noexcept { return dimensions_.height; }
  std::size_t stride_bytes() const noexcept { return stride_bytes_; }
  std::size_t size_bytes() const noexcept { return storage_.size(); }

  std::span<const std::byte> bytes() const noexcept {
    return std::span<const std::byte>(storage_.data(), storage_.size());
  }
  std::span<std::byte> mutable_bytes() noexcept {
    return std::span<std::byte>(storage_.data(), storage_.size());
  }

  bool operator==(const pixel_buffer& other) const;

 private:
  pixel_buffer(pixel_format format, image_dimensions dimensions,
               std::size_t stride_bytes, std::vector<std::byte> storage);

  pixel_format format_ = pixel_format::rgba8_unorm_premul;
  image_dimensions dimensions_{};
  std::size_t stride_bytes_ = 0;
  std::vector<std::byte> storage_;
};

struct convert_options {
  // Ordered 4x4 Bayer dither on reductions to 8 bits. Off by default
  // (rule 34); callers rendering gradients opt in.
  bool dither = false;
};

// The one named conversion call (rule 33). Dimensions are preserved.
// Same-format conversion is a bit-exact copy. See the file header for
// the fixed conversion semantics.
result<pixel_buffer> convert(const pixel_buffer& source,
                             pixel_format destination);
result<pixel_buffer> convert(const pixel_buffer& source,
                             pixel_format destination,
                             const convert_options& options);

}  // namespace qcore::image
