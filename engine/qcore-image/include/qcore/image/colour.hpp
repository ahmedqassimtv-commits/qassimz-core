// qcore::image — colour profiles, the portable ICC reader, and the
// six-step colour transform (ORDER 55 Part 2, rules 35 and 36).
// Pure C++20: no platform headers, no exceptions across the API.
//
// The model (rule 35) is the six-step pipeline Skia documents:
//   1. unpremultiply if the source is premultiplied;
//   2. linearise the source with its transfer function;
//   3. matrix the linear source into the connection space, XYZ D50;
//   4. matrix from XYZ D50 into the destination gamut;
//   5. encode with the inverse destination transfer function;
//   6. premultiply if the destination is premultiplied.
// Steps 3 and 4 are composed into a single 3x3 matrix at transform
// construction, and every step that is a no-op is skipped: when the
// two profiles match, is_identity() is true and apply() is a pure
// format conversion, bit-exact for a same-format call. The connection
// space is XYZ D50 and is not configurable in version 1.
//
// Profiles are matrix/TRC profiles (the ICC matrix class). A LUT-based
// profile (only 'A2B0'/'mAB ' style tags, no matrix tags) is refused
// with kImageProfileUnsupported rather than converted wrongly (rule
// 42 states the same refusal for the portable backend). ICC v4
// profiles are the norm; a v2 profile is read through the same reader
// (rule 35).
//
// An untagged image is treated as sRGB and the fact is recorded, never
// hidden (rule 35): profiled_image carries the assumed-sRGB flag in
// the same value as the pixels, and access() is the only way to reach
// the pixels, so the flag cannot be dropped between decode and
// transform (rule 37d).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/image/pixel.hpp"
#include "qcore/result.hpp"

namespace qcore::image {

// A CIE XYZ tristimulus value in the D50 connection space. The white
// point of a profile has Y = 1 by ICC convention.
struct xyz {
  double x = 0.0;
  double y = 0.0;
  double z = 0.0;

  bool operator==(const xyz& other) const = default;
};

// Row-major 3x3 matrix: out[r] = m[r][0]*in.x + m[r][1]*in.y +
// m[r][2]*in.z. A profile's matrix has the R, G, B primaries' XYZ
// values as its columns, so it maps linear RGB to XYZ D50.
struct matrix3x3 {
  std::array<std::array<double, 3>, 3> m{};

  bool operator==(const matrix3x3& other) const = default;
};

// One straight-alpha pixel with encoded (non-linear) channels in
// [0, 1] nominal range. Colour work is done on straight values: alpha
// is not part of colour (rule 35 step 1).
struct rgba_f {
  double r = 0.0;
  double g = 0.0;
  double b = 0.0;
  double a = 0.0;
};

enum class transfer_kind : std::uint8_t { srgb, gamma, parametric, table };

// A per-channel transfer function (tone reproduction curve).
// linearise() maps an encoded value to linear light; encode() is its
// inverse. Out-of-gamut values stay finite through both directions
// (the linear segment extends below zero); clamping happens only at
// quantization in the transform's apply().
struct transfer_function {
  transfer_kind kind = transfer_kind::srgb;
  // gamma kind: linearise(c) = c^gamma for c >= 0.
  double gamma = 1.0;
  // parametric kind (ICC 'para'): function_type 0..4 with parameters
  // [g, a, b, c, d, e, f] as the ICC specification defines them.
  std::uint32_t function_type = 0;
  std::array<double, 7> parameters{};
  // table kind (ICC 'curv' with more than one entry): normalized
  // values, evenly spaced over [0, 1], linearly interpolated. An empty
  // table with kind == table is invalid and never constructed.
  std::vector<double> table;

  double linearise(double encoded) const;
  double encode(double linear) const;

  bool operator==(const transfer_function& other) const = default;
};

// A matrix/TRC colour profile: the XYZ D50 matrix, the white point,
// and one transfer function per channel.
class colour_profile {
 public:
  // The built-in sRGB profile (IEC 61966-2-1 primaries, Bradford
  // D65-to-D50 adapted matrix, piecewise sRGB transfer function).
  static colour_profile srgb();

  // Builds a profile from ICC profile bytes through the portable
  // reader. Validation failures return their named codes (rule 37c);
  // a profile that fails validation is never assumed to be sRGB.
  static result<colour_profile> from_icc(std::span<const std::byte> bytes);

  const matrix3x3& matrix_to_xyz() const noexcept { return matrix_; }
  xyz white_point() const noexcept { return white_; }
  const transfer_function& transfer(std::size_t channel) const;
  const std::string& description() const noexcept { return description_; }

  bool operator==(const colour_profile& other) const = default;

 private:
  colour_profile(matrix3x3 matrix, xyz white,
                 std::array<transfer_function, 3> transfers,
                 std::string description);

  matrix3x3 matrix_{};
  xyz white_{};
  std::array<transfer_function, 3> transfers_{};
  std::string description_;
};

// What access() hands out: the pixels, their profile, and the
// assumed-sRGB flag in one value. There is no accessor that yields
// the pixels without the flag beside them (rule 37d).
struct profiled_pixels {
  const pixel_buffer& pixels;
  const colour_profile& profile;
  bool profile_assumed_srgb;
};

// An image whose pixels, colour profile, and assumed-profile flag are
// one value. The only constructors are the two factories, so a caller
// either supplies real ICC bytes or states "untagged" in the call
// itself; there is no path that yields pixels plus a silently assumed
// profile.
class profiled_image {
 public:
  // Tagged: parses the ICC bytes; a validation failure is the named
  // error from the reader, never an assumed sRGB.
  static result<profiled_image> create(pixel_buffer pixels,
                                       std::span<const std::byte> icc_bytes);

  // Untagged: the profile is sRGB and the assumed flag is true.
  static profiled_image untagged(pixel_buffer pixels);

  profiled_pixels access() const noexcept {
    return profiled_pixels{pixels_, profile_, profile_assumed_srgb_};
  }
  bool profile_assumed_srgb() const noexcept {
    return profile_assumed_srgb_;
  }

 private:
  profiled_image(pixel_buffer pixels, colour_profile profile,
                 bool profile_assumed_srgb);

  pixel_buffer pixels_;
  colour_profile profile_;
  bool profile_assumed_srgb_ = false;
};

// --- The portable ICC reader (rule 36a) ---------------------------------
//
// Bounded like the identifier layer of ORDER 54 rule 153: at most
// kIccMaxProfileBytes are read, the work is a single pass over the
// header and tag table (no recursion, no allocation proportional to
// anything but the tag count the size cap already bounds), and
// malformed input returns a named error. The 50 ms budget of rule 36a
// is structural: 4 MiB and one pass cannot approach it.

inline constexpr std::size_t kIccMaxProfileBytes =
    4ULL * 1024ULL * 1024ULL;
inline constexpr std::size_t kIccHeaderBytes = 128;

struct icc_tag {
  std::array<char, 4> signature{};
  std::uint32_t offset = 0;
  std::uint32_t size = 0;
};

struct icc_profile_info {
  std::uint32_t declared_size = 0;
  std::uint32_t version_major = 0;
  std::uint32_t version_minor = 0;
  std::array<char, 4> device_class{};
  std::array<char, 4> colour_space{};
  std::array<char, 4> pcs{};
  std::vector<icc_tag> tags;
};

// Parses and validates the 128-byte header and the tag table: the
// 'acsp' signature, the declared size against the bytes present, the
// version (2 and 4 accepted), and every tag's offset and size against
// the declared size. Each failure class has its own code.
result<icc_profile_info> parse_icc_profile(std::span<const std::byte> bytes);

// The raw bytes of one tag by signature (for example "rXYZ", "wtpt",
// "desc", "cprt"), or kImageProfileMissingTag naming the signature.
result<std::span<const std::byte>> icc_tag_data(
    std::span<const std::byte> profile, const icc_profile_info& info,
    std::string_view signature);

// --- The six-step transform (rule 35) ------------------------------------

class colour_transform {
 public:
  // Composes steps 3 and 4 into one matrix and works out which steps
  // are no-ops. Fails only if the destination matrix is singular,
  // which from_icc already refuses; srgb() cannot fail.
  static result<colour_transform> create(const colour_profile& source,
                                         const colour_profile& destination);

  // True when source and destination profiles match: all six steps
  // collapse and apply() is a pure format conversion (rule 37b).
  bool is_identity() const noexcept { return identity_; }

  // Steps 2-5 on one straight-alpha pixel: linearise, composed
  // matrix, encode. Alpha passes through untouched. Out-of-gamut
  // results are returned unclamped; clamping happens at quantization
  // in apply().
  rgba_f apply_pixel(rgba_f pixel) const;

  // The full pipeline: unpremultiply (step 1), apply_pixel (steps
  // 2-5), premultiply (step 6), quantized into the destination format
  // with the rounding rules of pixel.hpp. Dimensions are preserved.
  result<pixel_buffer> apply(const pixel_buffer& source,
                             pixel_format destination) const;

 private:
  colour_transform(colour_profile source, colour_profile destination,
                   matrix3x3 composed, bool identity, bool matrix_identity);

  colour_profile source_;
  colour_profile destination_;
  matrix3x3 composed_{};
  bool identity_ = false;
  bool matrix_identity_ = false;
};

// The decoder-facing entry point: builds the transform from the
// image's own profile (assumed sRGB when untagged, with the flag
// recorded on the image) and applies it. One transform type serves
// the untagged 8-bit case and the tagged 16-bit case alike (the
// rule 37 gate).
result<pixel_buffer> transform_image(const profiled_image& source,
                                     const colour_profile& destination_profile,
                                     pixel_format destination);

}  // namespace qcore::image
