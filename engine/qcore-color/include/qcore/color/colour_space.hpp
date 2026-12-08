// qcore::color::colour_space — linear-light working spaces (Rec.709,
// Rec.2100 PQ, Rec.2100 HLG with 1.0 = 203 cd/m^2) and Bradford chromatic
// adaptation for temperature and tint (ORDER 64 §3.2).
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>

namespace qcore::color {

// Reference white convention (ITU-R BT.2408 / reference): linear 1.0 = 203 nits.
inline constexpr float kReferenceWhiteNits = 203.0F;
inline constexpr float kPqPeakNits = 10000.0F;

enum class working_space : std::uint8_t {
  rec709 = 0,
  rec2100_pq = 1,
  rec2100_hlg = 2,
};

struct rgb_f32 {
  float r = 0.0F;
  float g = 0.0F;
  float b = 0.0F;
};

struct white_balance_params {
  float temperature = 0.0F;  // [-100, 100], warm positive, cool negative
  float tint = 0.0F;         // [-100, 100], magenta positive, green negative
};

using mat3f = std::array<std::array<float, 3>, 3>;

[[nodiscard]] std::string_view working_space_name(working_space space) noexcept;
[[nodiscard]] std::optional<working_space> parse_working_space(
    std::string_view name) noexcept;

// Transfer functions between display-encoded [0, 1] and scene/display linear
// light where 1.0 = 203 cd/m^2 for Rec.2100 PQ/HLG and 1.0 = reference white
// for Rec.709.
[[nodiscard]] float linear_to_encoded(float linear, working_space space) noexcept;
[[nodiscard]] float encoded_to_linear(float encoded, working_space space) noexcept;

// Rec.709 / Rec.2020 luminance in linear light.
[[nodiscard]] float linear_luma(rgb_f32 rgb, working_space space) noexcept;

// Builds a 3x3 Bradford chromatic adaptation matrix in the working space's
// linear RGB primaries, shifting D65 white along the CIE daylight locus
// (temperature) and orthogonal green-magenta Duv axis (tint).
[[nodiscard]] mat3f build_bradford_wb_matrix(white_balance_params params,
                                             working_space space) noexcept;

[[nodiscard]] rgb_f32 apply_mat3(const mat3f& mat, rgb_f32 rgb) noexcept;

// Converts linear RGB in `space` to CIE 1931 xy chromaticity (for tests and
// colour-science assertions).
struct chromaticity_xy {
  float x = 0.0F;
  float y = 0.0F;
};
[[nodiscard]] chromaticity_xy linear_rgb_to_xy(rgb_f32 rgb,
                                               working_space space) noexcept;

}  // namespace qcore::color
