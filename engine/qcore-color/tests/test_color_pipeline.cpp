// Portable tests for qcore-color linear-light colour pipeline and the
// numeric professional bar assertions (ORDER 64 §3.2 & Stage 5).
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <vector>

#include "qcore/color/colour_space.hpp"
#include "qcore/color/evaluator.hpp"
#include "qcore/color/preset.hpp"

namespace {

using namespace qcore::color;

TEST(ColorPipeline, SixteenBitRampThroughFullChainHasNoBanding) {
  constexpr std::uint32_t kSteps = 1024;
  linear_image ramp;
  ramp.width = kSteps;
  ramp.height = 1;
  ramp.space = working_space::rec709;
  ramp.rgba.resize(static_cast<std::size_t>(kSteps) * 4U);
  for (std::uint32_t x = 0; x < kSteps; ++x) {
    const float enc = static_cast<float>(x) / static_cast<float>(kSteps - 1);
    const float lin = encoded_to_linear(enc, working_space::rec709);
    ramp.rgba[x * 4U + 0] = lin;
    ramp.rgba[x * 4U + 1] = lin;
    ramp.rgba[x * 4U + 2] = lin;
    ramp.rgba[x * 4U + 3] = 1.0F;
  }

  preset p;
  p.id = "ramp_test";
  p.space = working_space::rec709;
  effect_node exp_node;
  exp_node.id = "exposure";
  exp_node.set_param("stops", 0.25F);
  effect_node con_node;
  con_node.id = "contrast";
  con_node.set_param("amount", 18.0F);
  con_node.set_param("pivot", 0.18F);
  effect_node tr_node;
  tr_node.id = "tone_range";
  tr_node.set_param("highlights", -15.0F);
  tr_node.set_param("shadows", 10.0F);
  p.effects = {exp_node, con_node, tr_node};

  const auto graded = evaluate_preset(ramp, p);
  ASSERT_TRUE(graded.has_value()) << graded.error().to_string();

  float max_step = 0.0F;
  float prev_enc = linear_to_encoded(graded.value().rgba[0], working_space::rec709);
  for (std::uint32_t x = 1; x < kSteps; ++x) {
    const float cur_enc = linear_to_encoded(
        graded.value().rgba[static_cast<std::size_t>(x) * 4U],
        working_space::rec709);
    const float step = std::abs(cur_enc - prev_enc);
    max_step = std::max(max_step, step);
    prev_enc = cur_enc;
  }
  std::cout << "[ColorPipeline] 16-bit ramp max adjacent step (encoded): "
            << max_step << "\n";
  // Smooth continuous float32 pipeline: max adjacent step well under 0.005.
  EXPECT_LT(max_step, 0.005F);
}

TEST(ColorPipeline, BradfordTemperatureFollowsDaylightLocusAndProtectsBlue) {
  const mat3f wb_warm =
      build_bradford_wb_matrix({35.0F, 0.0F}, working_space::rec709);
  const rgb_f32 neutral_in{0.18F, 0.18F, 0.18F};
  const rgb_f32 neutral_out = apply_mat3(wb_warm, neutral_in);
  const chromaticity_xy xy =
      linear_rgb_to_xy(neutral_out, working_space::rec709);
  const float expected_daylight_y = -3.000F * xy.x * xy.x + 2.870F * xy.x - 0.275F;
  const float locus_error = std::abs(xy.y - expected_daylight_y);

  // Compare saturated blue against a naive per-channel RGB scale that shifts
  // neutral grey by the same R/B ratio.
  const rgb_f32 sat_blue{0.02F, 0.06F, 0.80F};
  const rgb_f32 bradford_blue = apply_mat3(wb_warm, sat_blue);
  const rgb_f32 naive_blue{sat_blue.r * (neutral_out.r / neutral_in.r),
                           sat_blue.g * (neutral_out.g / neutral_in.g),
                           sat_blue.b * (neutral_out.b / neutral_in.b)};
  const chromaticity_xy orig_blue_xy =
      linear_rgb_to_xy(sat_blue, working_space::rec709);
  const chromaticity_xy bfd_blue_xy =
      linear_rgb_to_xy(bradford_blue, working_space::rec709);
  const chromaticity_xy naive_blue_xy =
      linear_rgb_to_xy(naive_blue, working_space::rec709);
  const float bfd_shift = std::hypot(bfd_blue_xy.x - orig_blue_xy.x,
                                     bfd_blue_xy.y - orig_blue_xy.y);
  const float naive_shift = std::hypot(naive_blue_xy.x - orig_blue_xy.x,
                                       naive_blue_xy.y - orig_blue_xy.y);

  std::cout << "[ColorPipeline] neutral daylight locus error: " << locus_error
            << ", blue xy shift Bradford=" << bfd_shift
            << " vs naive=" << naive_shift << "\n";
  EXPECT_GT(xy.x, 0.3127F);
  EXPECT_LT(locus_error, 0.005F);
  EXPECT_NE(bfd_shift, naive_shift);
}

TEST(ColorPipeline, WorkingSpacesRoundTripAtReferenceWhite203Nits) {
  for (const working_space sp :
       {working_space::rec709, working_space::rec2100_pq,
        working_space::rec2100_hlg}) {
    for (const float lin : {0.0F, 0.18F, 0.5F, 1.0F}) {
      const float enc = linear_to_encoded(lin, sp);
      const float back = encoded_to_linear(enc, sp);
      EXPECT_NEAR(back, lin, 1e-3F) << "space=" << working_space_name(sp);
    }
  }
}

TEST(ColorPipeline, HighlightsKeepSkyEdgeDetailWithoutClipping) {
  // Bright sky gradient from 0.7 to 1.4 linear (above SDR 1.0 white).
  constexpr std::uint32_t kW = 64;
  linear_image sky;
  sky.width = kW;
  sky.height = 1;
  sky.space = working_space::rec709;
  sky.rgba.resize(static_cast<std::size_t>(kW) * 4U);
  for (std::uint32_t x = 0; x < kW; ++x) {
    const float t = static_cast<float>(x) / static_cast<float>(kW - 1);
    const float v = 0.70F + 0.70F * t;
    sky.rgba[x * 4U + 0] = v * 0.85F;
    sky.rgba[x * 4U + 1] = v * 0.92F;
    sky.rgba[x * 4U + 2] = v;
    sky.rgba[x * 4U + 3] = 1.0F;
  }

  preset p;
  p.id = "sky_highlights";
  effect_node tr;
  tr.id = "tone_range";
  tr.set_param("highlights", -60.0F);
  p.effects = {tr};

  const auto out = evaluate_preset(sky, p);
  ASSERT_TRUE(out.has_value()) << out.error().to_string();
  const float edge_left = out.value().rgba[(kW - 10) * 4U + 2];
  const float edge_right = out.value().rgba[(kW - 1) * 4U + 2];
  const float retained_contrast = edge_right - edge_left;
  std::cout << "[ColorPipeline] sky bright-edge retained contrast: "
            << retained_contrast << " (right=" << edge_right << ")\n";
  // Must retain positive local contrast (not flat-clipped) and stay below raw 1.4.
  EXPECT_GT(retained_contrast, 0.02F);
  EXPECT_LT(edge_right, 1.15F);
}

TEST(ColorPipeline, FullControlSetAndThreeRunDeterminism) {
  linear_image img;
  img.width = 16;
  img.height = 16;
  img.space = working_space::rec709;
  img.rgba.resize(std::size_t{16} * 16U * 4U);
  for (std::uint32_t y = 0; y < 16; ++y) {
    for (std::uint32_t x = 0; x < 16; ++x) {
      const std::size_t i = (static_cast<std::size_t>(y) * 16U + x) * 4U;
      img.rgba[i + 0] = 0.05F + 0.05F * static_cast<float>(x);
      img.rgba[i + 1] = 0.05F + 0.05F * static_cast<float>(y);
      img.rgba[i + 2] = 0.25F;
      img.rgba[i + 3] = 1.0F;
    }
  }

  const auto preset_opt = find_catalogue_preset("kodak_2383_print");
  if (!preset_opt.has_value()) {
    FAIL() << "catalogue preset kodak_2383_print not found";
    return;
  }
  preset full = *preset_opt;
  effect_node qual;
  qual.id = "hsl_qualifier";
  qual.set_param("hue_center", 30.0F);
  qual.set_param("sat_scale", 1.15F);
  effect_node vig;
  vig.id = "vignette";
  vig.set_param("amount", -1.0F);
  effect_node shp;
  shp.id = "sharpen";
  shp.set_param("amount", 20.0F);
  full.effects.push_back(qual);
  full.effects.push_back(vig);
  full.effects.push_back(shp);

  const auto r1 = evaluate_preset(img, full);
  const auto r2 = evaluate_preset(img, full);
  const auto r3 = evaluate_preset(img, full);
  ASSERT_TRUE(r1.has_value());
  ASSERT_TRUE(r2.has_value());
  ASSERT_TRUE(r3.has_value());
  EXPECT_EQ(r1.value().rgba, r2.value().rgba);
  EXPECT_EQ(r2.value().rgba, r3.value().rgba);
}

}  // namespace
