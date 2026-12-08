// qcore::color::colour_space — Rec.709, Rec.2100 PQ/HLG, and Bradford
// chromatic adaptation (ORDER 64 §3.2).
#include "qcore/color/colour_space.hpp"

#include <algorithm>
#include <array>
#include <cmath>

namespace qcore::color {
namespace {

constexpr float kPqM1 = 2610.0F / 16384.0F;
constexpr float kPqM2 = 2523.0F / 32.0F;
constexpr float kPqC1 = 3424.0F / 4096.0F;
constexpr float kPqC2 = 2413.0F / 128.0F;
constexpr float kPqC3 = 2392.0F / 128.0F;

constexpr float kHlgA = 0.17883277F;
constexpr float kHlgB = 0.28466892F;
constexpr float kHlgC = 0.55991073F;

// Rec.709 / sRGB primaries to CIE XYZ (D65).
constexpr mat3f kRec709ToXyz = {{
    {0.41239080F, 0.35758434F, 0.18048079F},
    {0.21263901F, 0.71516868F, 0.07219232F},
    {0.01933082F, 0.11919478F, 0.95053215F},
}};

constexpr mat3f kXyzToRec709 = {{
    {3.24096994F, -1.53738318F, -0.49861076F},
    {-0.96924364F, 1.87596750F, 0.04155506F},
    {0.05563008F, -0.20397696F, 1.05697151F},
}};

// Rec.2020 primaries to CIE XYZ (D65).
constexpr mat3f kRec2020ToXyz = {{
    {0.63695805F, 0.14461690F, 0.16888098F},
    {0.26270021F, 0.67799807F, 0.05930172F},
    {0.00000000F, 0.02807269F, 1.06098506F},
}};

constexpr mat3f kXyzToRec2020 = {{
    {1.71665119F, -0.35567078F, -0.25336628F},
    {-0.66668435F, 1.61648124F, 0.01576855F},
    {0.01763986F, -0.04277061F, 0.94210312F},
}};

// Bradford cone response matrix M_BFD and its inverse.
constexpr mat3f kBradford = {{
    {0.8951000F, 0.2664000F, -0.1614000F},
    {-0.7502000F, 1.7135000F, 0.0367000F},
    {0.0389000F, -0.0685000F, 1.0296000F},
}};

constexpr mat3f kBradfordInv = {{
    {0.9869929F, -0.1470543F, 0.1599627F},
    {0.4323053F, 0.5183603F, 0.0492912F},
    {-0.0085287F, 0.0400428F, 0.9684867F},
}};

constexpr mat3f mat3_mul(const mat3f& a, const mat3f& b) noexcept {
  mat3f out{};
  for (std::size_t r = 0; r < 3; ++r) {
    for (std::size_t c = 0; c < 3; ++c) {
      out[r][c] = a[r][0] * b[0][c] + a[r][1] * b[1][c] + a[r][2] * b[2][c];
    }
  }
  return out;
}

constexpr mat3f rgb_to_xyz_matrix(working_space space) noexcept {
  if (space == working_space::rec709) {
    return kRec709ToXyz;
  }
  return kRec2020ToXyz;
}

constexpr mat3f xyz_to_rgb_matrix(working_space space) noexcept {
  if (space == working_space::rec709) {
    return kXyzToRec709;
  }
  return kXyzToRec2020;
}

// CIE daylight locus chromaticity (x_D, y_D) from correlated colour
// temperature T in Kelvin (4000..25000 K; CIE 15:2004).
chromaticity_xy daylight_locus_xy(float kelvin) noexcept {
  const float t = std::clamp(kelvin, 2500.0F, 25000.0F);
  const float inv_t = 1000.0F / t;
  const float inv_t2 = inv_t * inv_t;
  const float inv_t3 = inv_t2 * inv_t;
  float x = 0.0F;
  if (t <= 7000.0F) {
    x = -4.6070F * inv_t3 + 2.9678F * inv_t2 + 0.09911F * inv_t + 0.244063F;
  } else {
    x = -2.0064F * inv_t3 + 1.9018F * inv_t2 + 0.24748F * inv_t + 0.237040F;
  }
  const float y = -3.000F * x * x + 2.870F * x - 0.275F;
  return {x, y};
}

rgb_f32 xy_to_xyz_unit_y(chromaticity_xy xy) noexcept {
  const float safe_y = std::max(xy.y, 1e-5F);
  return {xy.x / safe_y, 1.0F, (1.0F - xy.x - xy.y) / safe_y};
}

}  // namespace

std::string_view working_space_name(working_space space) noexcept {
  switch (space) {
    case working_space::rec709:
      return "rec709";
    case working_space::rec2100_pq:
      return "rec2100_pq";
    case working_space::rec2100_hlg:
      return "rec2100_hlg";
  }
  return "rec709";
}

std::optional<working_space> parse_working_space(
    std::string_view name) noexcept {
  if (name == "rec709") {
    return working_space::rec709;
  }
  if (name == "rec2100_pq") {
    return working_space::rec2100_pq;
  }
  if (name == "rec2100_hlg") {
    return working_space::rec2100_hlg;
  }
  return std::nullopt;
}

float linear_to_encoded(float linear, working_space space) noexcept {
  if (!std::isfinite(linear) || linear <= 0.0F) {
    return 0.0F;
  }
  switch (space) {
    case working_space::rec709: {
      // ITU-R BT.709 OETF
      if (linear < 0.018F) {
        return 4.5F * linear;
      }
      return 1.099F * std::pow(linear, 0.45F) - 0.099F;
    }
    case working_space::rec2100_pq: {
      // SMPTE ST 2084 inverse EOTF with 1.0 = 203 cd/m^2
      const float y =
          std::clamp(linear * (kReferenceWhiteNits / kPqPeakNits), 0.0F, 1.0F);
      const float ym1 = std::pow(y, kPqM1);
      const float num = kPqC1 + kPqC2 * ym1;
      const float den = 1.0F + kPqC3 * ym1;
      return std::pow(num / den, kPqM2);
    }
    case working_space::rec2100_hlg: {
      // ARIB STD-B67 / ITU-R BT.2100 HLG OETF (scene linear scaled so 1.0
      // maps to 75% HLG reference white -> E = linear * 0.26496256)
      const float e = std::clamp(linear * 0.26496256F, 0.0F, 1.0F);
      if (e <= 1.0F / 12.0F) {
        return std::sqrt(3.0F * e);
      }
      return kHlgA * std::log(12.0F * e - kHlgB) + kHlgC;
    }
  }
  return 0.0F;
}

float encoded_to_linear(float encoded, working_space space) noexcept {
  if (!std::isfinite(encoded) || encoded <= 0.0F) {
    return 0.0F;
  }
  switch (space) {
    case working_space::rec709: {
      if (encoded < 0.081F) {
        return encoded / 4.5F;
      }
      return std::pow((encoded + 0.099F) / 1.099F, 1.0F / 0.45F);
    }
    case working_space::rec2100_pq: {
      const float e = std::clamp(encoded, 0.0F, 1.0F);
      const float ep = std::pow(e, 1.0F / kPqM2);
      const float num = std::max(ep - kPqC1, 0.0F);
      const float den = std::max(kPqC2 - kPqC3 * ep, 1e-6F);
      const float y = std::pow(num / den, 1.0F / kPqM1);
      return y * (kPqPeakNits / kReferenceWhiteNits);
    }
    case working_space::rec2100_hlg: {
      const float e = std::clamp(encoded, 0.0F, 1.0F);
      float scene = 0.0F;
      if (e <= 0.5F) {
        scene = (e * e) / 3.0F;
      } else {
        scene = (std::exp((e - kHlgC) / kHlgA) + kHlgB) / 12.0F;
      }
      return scene / 0.26496256F;
    }
  }
  return 0.0F;
}

float linear_luma(rgb_f32 rgb, working_space space) noexcept {
  if (space == working_space::rec709) {
    return 0.21263901F * rgb.r + 0.71516868F * rgb.g + 0.07219232F * rgb.b;
  }
  return 0.26270021F * rgb.r + 0.67799807F * rgb.g + 0.05930172F * rgb.b;
}

rgb_f32 apply_mat3(const mat3f& mat, rgb_f32 rgb) noexcept {
  return {
      mat[0][0] * rgb.r + mat[0][1] * rgb.g + mat[0][2] * rgb.b,
      mat[1][0] * rgb.r + mat[1][1] * rgb.g + mat[1][2] * rgb.b,
      mat[2][0] * rgb.r + mat[2][1] * rgb.g + mat[2][2] * rgb.b,
  };
}

mat3f build_bradford_wb_matrix(white_balance_params params,
                               working_space space) noexcept {
  if (std::abs(params.temperature) < 1e-5F && std::abs(params.tint) < 1e-5F) {
    return {{{1.0F, 0.0F, 0.0F}, {0.0F, 1.0F, 0.0F}, {0.0F, 0.0F, 1.0F}}};
  }

  // Reference illuminant D65 (6504 K).
  const chromaticity_xy d65_xy = daylight_locus_xy(6504.0F);

  // Map temperature [-100, 100] in mireds around D65 (153.75 mireds):
  // positive temperature -> warmer image (higher target mireds, lower K).
  const float base_mired = 1000000.0F / 6504.0F;
  const float target_mired =
      std::clamp(base_mired + params.temperature * 0.85F, 50.0F, 360.0F);
  const float target_kelvin = 1000000.0F / target_mired;

  chromaticity_xy dst_xy = daylight_locus_xy(target_kelvin);
  // Tint shifts orthogonal to daylight locus (negative y = magenta, positive = green).
  dst_xy.y = std::clamp(dst_xy.y - params.tint * 0.00045F, 0.15F, 0.55F);

  const rgb_f32 src_white = xy_to_xyz_unit_y(d65_xy);
  const rgb_f32 dst_white = xy_to_xyz_unit_y(dst_xy);

  const rgb_f32 src_cone = apply_mat3(kBradford, src_white);
  const rgb_f32 dst_cone = apply_mat3(kBradford, dst_white);

  const mat3f scale = {{
      {dst_cone.r / std::max(src_cone.r, 1e-6F), 0.0F, 0.0F},
      {0.0F, dst_cone.g / std::max(src_cone.g, 1e-6F), 0.0F},
      {0.0F, 0.0F, dst_cone.b / std::max(src_cone.b, 1e-6F)},
  }};

  const mat3f adapt_xyz = mat3_mul(kBradfordInv, mat3_mul(scale, kBradford));
  return mat3_mul(xyz_to_rgb_matrix(space),
                  mat3_mul(adapt_xyz, rgb_to_xyz_matrix(space)));
}

chromaticity_xy linear_rgb_to_xy(rgb_f32 rgb, working_space space) noexcept {
  const rgb_f32 xyz = apply_mat3(rgb_to_xyz_matrix(space), rgb);
  const float sum = xyz.r + xyz.g + xyz.b;
  if (sum <= 1e-7F) {
    return {0.0F, 0.0F};
  }
  return {xyz.r / sum, xyz.g / sum};
}

}  // namespace qcore::color
