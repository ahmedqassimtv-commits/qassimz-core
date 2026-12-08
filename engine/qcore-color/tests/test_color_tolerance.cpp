// Golden-image tolerance suite for the eleven colour controls (ORDER 64
// section 3.2, "the professional bar, written as tests").
//
// One test per control. Each test drives a small, fully specified input image
// through a single effect and asserts a numeric output. Where an expectation
// is a literal it was computed from the equation documented for that control
// in docs/PROFESSIONAL-BAR.md, not read back from this implementation; the
// derivation is in the comment above the assertion.
//
// Tolerances are stated per assertion. They allow for float32 rounding only.
// Nothing here compares against another application's output, and no test in
// this file claims parity with any other application.
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include "qcore/color/colour_space.hpp"
#include "qcore/color/evaluator.hpp"
#include "qcore/color/preset.hpp"

namespace {

using namespace qcore::color;

// Width and height grouped into one type, so a call site cannot swap them.
struct image_extent {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
};

// Builds a width x height image where every pixel carries the same linear
// light RGB value and alpha 1.0.
linear_image solid_image(image_extent extent, rgb_f32 colour) {
  linear_image img;
  img.width = extent.width;
  img.height = extent.height;
  img.space = working_space::rec709;
  img.rgba.resize(static_cast<std::size_t>(extent.width) * extent.height * 4U);
  for (std::size_t p = 0;
       p < static_cast<std::size_t>(extent.width) * extent.height; ++p) {
    img.rgba[p * 4U + 0] = colour.r;
    img.rgba[p * 4U + 1] = colour.g;
    img.rgba[p * 4U + 2] = colour.b;
    img.rgba[p * 4U + 3] = 1.0F;
  }
  return img;
}

// A 1x1 image of one linear-light colour: the shape most of these tests need.
linear_image solid_pixel(rgb_f32 colour) {
  return solid_image(image_extent{1U, 1U}, colour);
}

// A preset carrying exactly one effect, so a test measures one control.
preset single_effect(const std::string& id) {
  preset p;
  p.id = "tolerance_" + id;
  p.name = "tolerance " + id;
  p.family = "test";
  p.rationale = "single control tolerance probe";
  p.space = working_space::rec709;
  effect_node node;
  node.id = id;
  p.effects.push_back(node);
  return p;
}

rgb_f32 pixel(const linear_image& img, std::size_t index) {
  return {img.rgba[index * 4U + 0], img.rgba[index * 4U + 1],
          img.rgba[index * 4U + 2]};
}

// Standard HSL of an encoded value, used only to state what a hue test means.
struct hsl_value {
  float h = 0.0F;
  float s = 0.0F;
  float l = 0.0F;
};

hsl_value to_hsl(float r, float g, float b) {
  const float cmax = std::max({r, g, b});
  const float cmin = std::min({r, g, b});
  const float delta = cmax - cmin;
  hsl_value out;
  out.l = 0.5F * (cmax + cmin);
  if (delta > 1e-6F) {
    const float denom = 1.0F - std::abs(2.0F * out.l - 1.0F);
    out.s = denom > 1e-6F ? delta / denom : 0.0F;
    if (cmax == r) {
      out.h = 60.0F * std::fmod((g - b) / delta, 6.0F);
    } else if (cmax == g) {
      out.h = 60.0F * ((b - r) / delta + 2.0F);
    } else {
      out.h = 60.0F * ((r - g) / delta + 4.0F);
    }
    if (out.h < 0.0F) {
      out.h += 360.0F;
    }
  }
  return out;
}

// 1. exposure: rgb *= 2^stops in scene-linear light, no clamp.
TEST(ColorTolerance, ExposureStopsArePowersOfTwoWithNoClamp) {
  preset p = single_effect("exposure");
  p.effects[0].set_param("stops", 1.0F);
  const auto up = evaluate_preset(solid_pixel(rgb_f32{0.18F, 0.18F, 0.18F}), p);
  ASSERT_TRUE(up.has_value()) << up.error().to_string();
  // 0.18 * 2^1 = 0.36 exactly.
  EXPECT_NEAR(pixel(up.value(), 0).r, 0.36F, 1e-6F);
  EXPECT_NEAR(pixel(up.value(), 0).g, 0.36F, 1e-6F);
  EXPECT_NEAR(pixel(up.value(), 0).b, 0.36F, 1e-6F);

  preset down = single_effect("exposure");
  down.effects[0].set_param("stops", -2.0F);
  const auto lower =
      evaluate_preset(solid_pixel(rgb_f32{0.18F, 0.18F, 0.18F}), down);
  ASSERT_TRUE(lower.has_value()) << lower.error().to_string();
  // 0.18 * 2^-2 = 0.045 exactly.
  EXPECT_NEAR(pixel(lower.value(), 0).r, 0.045F, 1e-7F);

  // HDR headroom survives: 1.0 linear pushed two stops is 4.0, not 1.0.
  preset hdr = single_effect("exposure");
  hdr.effects[0].set_param("stops", 2.0F);
  const auto bright =
      evaluate_preset(solid_pixel(rgb_f32{1.0F, 1.0F, 1.0F}), hdr);
  ASSERT_TRUE(bright.has_value()) << bright.error().to_string();
  EXPECT_NEAR(pixel(bright.value(), 0).r, 4.0F, 1e-5F);
  std::cout << "[ColorTolerance] exposure 1.0 + 2 stops = "
            << pixel(bright.value(), 0).r << "\n";
}

// 2. contrast: pivot anchored power law, out = pivot *
// (in/pivot)^(2^(amount/100)).
TEST(ColorTolerance, ContrastIsPivotAnchoredPowerLaw) {
  preset p = single_effect("contrast");
  p.effects[0].set_param("amount", 100.0F);
  p.effects[0].set_param("pivot", 0.18F);
  // amount 100 gives k = 2^1 = 2, so 0.36 -> 0.18 * (0.36/0.18)^2 = 0.72.
  const auto out =
      evaluate_preset(solid_pixel(rgb_f32{0.36F, 0.36F, 0.36F}), p);
  ASSERT_TRUE(out.has_value()) << out.error().to_string();
  EXPECT_NEAR(pixel(out.value(), 0).r, 0.72F, 1e-5F);

  // The pivot itself is a fixed point at any amount.
  preset pivot_only = single_effect("contrast");
  pivot_only.effects[0].set_param("amount", 100.0F);
  pivot_only.effects[0].set_param("pivot", 0.18F);
  const auto at_pivot =
      evaluate_preset(solid_pixel(rgb_f32{0.18F, 0.18F, 0.18F}), pivot_only);
  ASSERT_TRUE(at_pivot.has_value()) << at_pivot.error().to_string();
  EXPECT_NEAR(pixel(at_pivot.value(), 0).r, 0.18F, 1e-6F);
  std::cout << "[ColorTolerance] contrast amount 100, 0.36 -> "
            << pixel(out.value(), 0).r << "\n";
}

// 3. tone_range: range limited highlight operator, no hard clip.
TEST(ColorTolerance, ToneRangeHighlightsCompressWithoutClipping) {
  preset p = single_effect("tone_range");
  p.effects[0].set_param("highlights", -100.0F);
  const auto out = evaluate_preset(solid_pixel(rgb_f32{1.0F, 1.0F, 1.0F}), p);
  ASSERT_TRUE(out.has_value()) << out.error().to_string();

  // Derived from the documented operator at a pixel whose Rec.709 luma is 1.0:
  //   w_high  = smoothstep(0.22, 1.05, 1.0) = 0.98955
  //   stops   = highlights * 0.85 * w_high  = -1.0 * 0.85 * 0.98955 = -0.84112
  //   out     = 1.0 * 2^-0.84112 = 0.55821
  const float expected = 0.55821F;
  EXPECT_NEAR(pixel(out.value(), 0).r, expected, 2e-3F);
  EXPECT_LT(pixel(out.value(), 0).r, 1.0F);
  EXPECT_GT(pixel(out.value(), 0).r, 0.0F);
  std::cout << "[ColorTolerance] tone_range highlights -100 at luma 1.0 = "
            << pixel(out.value(), 0).r << " (expected " << expected << ")\n";
}

// 4. white_balance: Bradford chromatic adaptation, not per channel RGB scaling.
TEST(ColorTolerance, WhiteBalanceBradfordMovesNeutralToWarmLocus) {
  preset p = single_effect("white_balance");
  p.effects[0].set_param("temperature", 35.0F);
  const auto out =
      evaluate_preset(solid_pixel(rgb_f32{0.18F, 0.18F, 0.18F}), p);
  ASSERT_TRUE(out.has_value()) << out.error().to_string();
  const rgb_f32 o = pixel(out.value(), 0);

  // Derived from the documented chain: D65 (0.31271, 0.32912) to the daylight
  // locus at 6504 K shifted by +35 * 0.85 mireds = 5449.5 K, Bradford cone
  // response, Rec.709 primaries. Neutral 0.18 in becomes (0.19998, 0.17746,
  // 0.14631).
  EXPECT_NEAR(o.r, 0.19998F, 2e-3F);
  EXPECT_NEAR(o.g, 0.17746F, 2e-3F);
  EXPECT_NEAR(o.b, 0.14631F, 2e-3F);
  EXPECT_GT(o.r, o.b);

  // The adapted neutral sits on the daylight locus, within 0.002 in CIE xy.
  const chromaticity_xy xy = linear_rgb_to_xy(o, working_space::rec709);
  const float locus_y = -3.0F * xy.x * xy.x + 2.87F * xy.x - 0.275F;
  EXPECT_NEAR(xy.y, locus_y, 2e-3F);
  std::cout << "[ColorTolerance] white_balance +35 on 0.18 grey: xy=(" << xy.x
            << ", " << xy.y << ") locus y=" << locus_y << "\n";
}

// 5. colour_intensity: saturation and vibrance are distinct operators.
TEST(ColorTolerance, ColourIntensitySaturationZeroCollapsesToLuma) {
  preset p = single_effect("colour_intensity");
  p.effects[0].set_param("saturation", 0.0F);
  const auto out = evaluate_preset(solid_pixel(rgb_f32{0.5F, 0.2F, 0.1F}), p);
  ASSERT_TRUE(out.has_value()) << out.error().to_string();
  const rgb_f32 o = pixel(out.value(), 0);

  // Rec.709 luma of (0.5, 0.2, 0.1) = 0.21263901*0.5 + 0.71516868*0.2 +
  // 0.07219232*0.1 = 0.256573.
  const float luma = 0.256573F;
  EXPECT_NEAR(o.r, luma, 1e-5F);
  EXPECT_NEAR(o.g, luma, 1e-5F);
  EXPECT_NEAR(o.b, luma, 1e-5F);

  // Saturation 200 doubles the distance from luma: luma + 2*(v - luma).
  preset twice = single_effect("colour_intensity");
  twice.effects[0].set_param("saturation", 200.0F);
  const auto doubled =
      evaluate_preset(solid_pixel(rgb_f32{0.5F, 0.2F, 0.1F}), twice);
  ASSERT_TRUE(doubled.has_value()) << doubled.error().to_string();
  EXPECT_NEAR(pixel(doubled.value(), 0).r, luma + 2.0F * (0.5F - luma), 1e-5F);
  EXPECT_NEAR(pixel(doubled.value(), 0).b, luma + 2.0F * (0.1F - luma), 1e-5F);

  // Vibrance lifts a muted colour further than an already saturated one.
  // The chroma factor is 1 + vibrance * (1 - current_sat), where current_sat
  // is (max - min) / max in linear light: 0.26667 for the muted pixel and
  // 0.87500 for the vivid one, so the factors are 1.73333 and 1.12500.
  preset vib = single_effect("colour_intensity");
  vib.effects[0].set_param("saturation", 100.0F);
  vib.effects[0].set_param("vibrance", 100.0F);
  const auto muted =
      evaluate_preset(solid_pixel(rgb_f32{0.30F, 0.25F, 0.22F}), vib);
  const auto vivid =
      evaluate_preset(solid_pixel(rgb_f32{0.8F, 0.1F, 0.1F}), vib);
  ASSERT_TRUE(muted.has_value()) << muted.error().to_string();
  ASSERT_TRUE(vivid.has_value()) << vivid.error().to_string();
  auto chroma_factor = [](float out_r, float in_r, float luma) {
    return (out_r - luma) / (in_r - luma);
  };
  const float muted_luma =
      0.21263901F * 0.30F + 0.71516868F * 0.25F + 0.07219232F * 0.22F;
  const float vivid_luma =
      0.21263901F * 0.8F + 0.71516868F * 0.1F + 0.07219232F * 0.1F;
  const float muted_factor =
      chroma_factor(pixel(muted.value(), 0).r, 0.30F, muted_luma);
  const float vivid_factor =
      chroma_factor(pixel(vivid.value(), 0).r, 0.8F, vivid_luma);
  std::cout << "[ColorTolerance] vibrance chroma factor muted=" << muted_factor
            << " vivid=" << vivid_factor << "\n";
  EXPECT_NEAR(muted_factor, 1.73333F, 1e-4F);
  EXPECT_NEAR(vivid_factor, 1.12500F, 1e-4F);
  EXPECT_GT(muted_factor, vivid_factor);
}

// 6. curves: monotone spline on the encoded domain, linear extension above 1.0.
TEST(ColorTolerance, CurvesLumaSplineLiftsMidtonesOnEncodedDomain) {
  preset p = single_effect("curves");
  p.effects[0].set_curve("luma", {{0.0F, 0.0F}, {0.5F, 0.6F}, {1.0F, 1.0F}});
  const auto out =
      evaluate_preset(solid_pixel(rgb_f32{0.18F, 0.18F, 0.18F}), p);
  ASSERT_TRUE(out.has_value()) << out.error().to_string();

  // 0.18 linear is 0.409008 encoded under the BT.709 OETF. A monotone
  // Fritsch-Carlson Hermite through (0,0), (0.5,0.6), (1,1) evaluates to
  // 0.502987 there, a ratio of 1.45819 in linear light, so the output is
  // 0.18 * 1.45819 = 0.262474.
  const float expected = 0.262474F;
  EXPECT_NEAR(pixel(out.value(), 0).r, expected, 1e-3F);
  EXPECT_NEAR(pixel(out.value(), 0).g, expected, 1e-3F);
  EXPECT_GT(pixel(out.value(), 0).r, 0.18F);

  // An identity curve changes nothing beyond float32 rounding.
  preset identity = single_effect("curves");
  identity.effects[0].set_curve(
      "luma", {{0.0F, 0.0F}, {0.25F, 0.25F}, {0.5F, 0.5F}, {1.0F, 1.0F}});
  const auto flat =
      evaluate_preset(solid_pixel(rgb_f32{0.18F, 0.18F, 0.18F}), identity);
  ASSERT_TRUE(flat.has_value()) << flat.error().to_string();
  EXPECT_NEAR(pixel(flat.value(), 0).r, 0.18F, 1e-4F);
  std::cout << "[ColorTolerance] curves luma midtone lift 0.18 -> "
            << pixel(out.value(), 0).r << " (expected " << expected << ")\n";
}

// 7. wheels: lift, gamma and gain per channel, ASC CDL style, no clamp.
TEST(ColorTolerance, WheelsGainAndGammaPerChannel) {
  preset p = single_effect("wheels");
  p.effects[0].set_param("gain_r", 2.0F);
  p.effects[0].set_param("gamma_g", 2.0F);
  const auto out =
      evaluate_preset(solid_pixel(rgb_f32{0.25F, 0.25F, 0.25F}), p);
  ASSERT_TRUE(out.has_value()) << out.error().to_string();
  const rgb_f32 o = pixel(out.value(), 0);
  // gain 2 on red: 0.25 * 2 = 0.5. gamma 2 on green: 0.25^(1/2) = 0.5.
  // blue is untouched at 0.25.
  EXPECT_NEAR(o.r, 0.5F, 1e-6F);
  EXPECT_NEAR(o.g, 0.5F, 1e-6F);
  EXPECT_NEAR(o.b, 0.25F, 1e-6F);

  // A negative lift is applied to the black point and must not clamp at 0.
  preset lift = single_effect("wheels");
  lift.effects[0].set_param("lift_b", -0.2F);
  const auto lifted =
      evaluate_preset(solid_pixel(rgb_f32{0.1F, 0.1F, 0.1F}), lift);
  ASSERT_TRUE(lifted.has_value()) << lifted.error().to_string();
  // out = 0.1 + (-0.2) * (1 - 0.1) = -0.08, preserved.
  EXPECT_NEAR(pixel(lifted.value(), 0).b, -0.08F, 1e-6F);
  std::cout << "[ColorTolerance] wheels lift_b -0.2 at 0.1 = "
            << pixel(lifted.value(), 0).b << "\n";
}

// 8. hsl_qualifier: a smooth matte that shifts hue, saturation and luma.
TEST(ColorTolerance, HslQualifierShiftsHueInsideTheMatteOnly) {
  // Encoded (0.8, 0.5, 0.2) is hue 30.0, saturation 0.6, lightness 0.5.
  const float r_lin = encoded_to_linear(0.8F, working_space::rec709);
  const float g_lin = encoded_to_linear(0.5F, working_space::rec709);
  const float b_lin = encoded_to_linear(0.2F, working_space::rec709);

  preset p = single_effect("hsl_qualifier");
  p.effects[0].set_param("hue_center", 30.0F);
  p.effects[0].set_param("hue_width", 60.0F);
  p.effects[0].set_param("softness", 0.15F);
  p.effects[0].set_param("hue_shift", 60.0F);
  p.effects[0].set_param("sat_scale", 1.0F);
  p.effects[0].set_param("luma_shift", 0.0F);

  const auto out =
      evaluate_preset(solid_pixel(rgb_f32{r_lin, g_lin, b_lin}), p);
  ASSERT_TRUE(out.has_value()) << out.error().to_string();
  const rgb_f32 o = pixel(out.value(), 0);
  const hsl_value hsl =
      to_hsl(linear_to_encoded(o.r, working_space::rec709),
             linear_to_encoded(o.g, working_space::rec709),
             linear_to_encoded(o.b, working_space::rec709));
  // Inside the matte the mask is 1.0, so the hue moves by exactly 60 degrees
  // and saturation and lightness are unchanged.
  EXPECT_NEAR(hsl.h, 90.0F, 0.5F);
  EXPECT_NEAR(hsl.s, 0.6F, 2e-3F);
  EXPECT_NEAR(hsl.l, 0.5F, 2e-3F);

  // A pixel far outside the hue window is untouched.
  const float far_r = encoded_to_linear(0.2F, working_space::rec709);
  const float far_b = encoded_to_linear(0.8F, working_space::rec709);
  const auto untouched =
      evaluate_preset(solid_pixel(rgb_f32{far_r, far_r, far_b}), p);
  ASSERT_TRUE(untouched.has_value()) << untouched.error().to_string();
  EXPECT_NEAR(pixel(untouched.value(), 0).b, far_b, 1e-6F);
  std::cout << "[ColorTolerance] hsl_qualifier hue 30 -> " << hsl.h
            << " deg, s=" << hsl.s << ", l=" << hsl.l << "\n";
}

// 9. vignette: elliptical radial falloff, centre untouched, corner at a known
// gain.
TEST(ColorTolerance, VignetteCentreUntouchedAndCornerAtDocumentedGain) {
  preset p = single_effect("vignette");
  p.effects[0].set_param("amount", -1.0F);
  p.effects[0].set_param("midpoint", 50.0F);
  p.effects[0].set_param("roundness", 0.0F);
  p.effects[0].set_param("feather", 50.0F);

  const linear_image flat_frame =
      solid_image(image_extent{5U, 5U}, rgb_f32{0.5F, 0.5F, 0.5F});
  const auto out = evaluate_preset(flat_frame, p);
  ASSERT_TRUE(out.has_value()) << out.error().to_string();

  // Centre pixel (2,2): normalised distance 0, falloff 0, gain 2^0 = 1.
  const std::size_t centre = static_cast<std::size_t>(2) * 5U + 2U;
  EXPECT_NEAR(pixel(out.value(), centre).r, 0.5F, 1e-6F);

  // Corner (0,0): normalised distance sqrt(0.8^2 + 0.8^2) = 1.13137 with a
  // 5 pixel frame, which is past the end of the falloff band (0.40 to 0.85),
  // so falloff is 1.0 and the gain is 2^(-1 * 0.45 * 1.0) = 0.732043.
  const float corner_gain = 0.732043F;
  EXPECT_NEAR(pixel(out.value(), 0).r, 0.5F * corner_gain, 1e-5F);
  std::cout << "[ColorTolerance] vignette corner gain " << corner_gain
            << " -> " << pixel(out.value(), 0).r << "\n";
}

// 10. grain: deterministic hash noise, bounded amplitude, reproducible.
TEST(ColorTolerance, GrainIsDeterministicAndAmplitudeBounded) {
  preset p = single_effect("grain");
  p.effects[0].set_param("amount", 100.0F);
  p.effects[0].set_param("size", 1.0F);
  p.effects[0].set_param("seed", 7.0F);

  const linear_image base =
      solid_image(image_extent{8U, 8U}, rgb_f32{0.18F, 0.18F, 0.18F});
  const auto a = evaluate_preset(base, p);
  const auto b = evaluate_preset(base, p);
  ASSERT_TRUE(a.has_value()) << a.error().to_string();
  ASSERT_TRUE(b.has_value()) << b.error().to_string();
  EXPECT_EQ(a.value().rgba, b.value().rgba);

  // Pixel (0,0) with seed 7: the SplitMix64 stream yields u = 0.27030, so
  // n = 2u - 1 = -0.45939 and delta = n * 1.0 * 0.06 * weight, where
  // weight = 4 * 0.18 * 0.82 + 0.15 = 0.7404, giving -0.0204077.
  EXPECT_NEAR(pixel(a.value(), 0).r - 0.18F, -0.0204077F, 1e-5F);

  // The envelope bounds every pixel: |delta| <= amount * 0.06 * weight_max,
  // with weight_max = 1.15 at middle grey.
  const float bound = 0.06F * 1.15F;
  float max_abs = 0.0F;
  for (std::size_t i = 0; i < 64U; ++i) {
    max_abs = std::max(max_abs, std::abs(pixel(a.value(), i).r - 0.18F));
  }
  std::cout << "[ColorTolerance] grain max |delta| " << max_abs
            << " (bound " << bound << ")\n";
  EXPECT_LE(max_abs, bound + 1e-6F);
  EXPECT_GT(max_abs, 0.0F);
}

// 11. sharpen: documented 3x3 Gaussian unsharp mask, negative lobes preserved.
TEST(ColorTolerance, SharpenImpulseMatchesDocumentedKernel) {
  linear_image img;
  img.width = 5;
  img.height = 5;
  img.space = working_space::rec709;
  constexpr std::size_t kPixels = 25U;
  img.rgba.assign(kPixels * 4U, 0.0F);
  for (std::size_t i = 0; i < kPixels; ++i) {
    img.rgba[i * 4U + 3] = 1.0F;
  }
  const std::size_t centre = static_cast<std::size_t>(2) * 5U + 2U;
  img.rgba[centre * 4U + 0] = 0.5F;
  img.rgba[centre * 4U + 1] = 0.5F;
  img.rgba[centre * 4U + 2] = 0.5F;

  preset p = single_effect("sharpen");
  p.effects[0].set_param("amount", 100.0F);
  const auto out = evaluate_preset(img, p);
  ASSERT_TRUE(out.has_value()) << out.error().to_string();

  // amount 100 gives strength = 1.25. The blur at the centre of a [1 2 1; 2 4
  // 2; 1 2 1]/16 kernel over this impulse is 4/16 * 0.5 = 0.125, so the centre
  // becomes 0.5 + 1.25 * (0.5 - 0.125) = 0.96875.
  EXPECT_NEAR(pixel(out.value(), centre).r, 0.96875F, 1e-6F);

  // The neighbour above the impulse has blur 2/16 * 0.5 = 0.0625 and original
  // value 0, so it goes negative: 0 + 1.25 * (0 - 0.0625) = -0.078125. A
  // clamped pipeline would return 0 here.
  const std::size_t above = static_cast<std::size_t>(1) * 5U + 2U;
  EXPECT_NEAR(pixel(out.value(), above).r, -0.078125F, 1e-6F);
  std::cout << "[ColorTolerance] sharpen centre "
            << pixel(out.value(), centre).r << ", neighbour "
            << pixel(out.value(), above).r << "\n";
}

}  // namespace
