// qcore-image colour transform tests (ORDER 55 rules 35 and 37b/d):
// the identity case is bit-exact, the composed matrix matches
// hand-computed vectors, and an untagged 8-bit image and a tagged
// 16-bit image both reach the canonical working format through the
// one transform type (the rule 37 gate).
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>
#include <vector>

#include "icc_profile_builder.hpp"
#include "qcore/image/colour.hpp"
#include "qcore/image/errors.hpp"
#include "qcore/image/pixel.hpp"

namespace {

using qcore::image::colour_profile;
using qcore::image::colour_transform;
using qcore::image::image_dimensions;
using qcore::image::pixel_buffer;
using qcore::image::pixel_format;
using qcore::image::profiled_image;
using qcore::image::rgba_f;
using qcore::image::test_support::adobe_identity_trc_tags;
using qcore::image::test_support::adobe_rgb_tags;
using qcore::image::test_support::build_profile;
using qcore::image::test_support::profile_options;
using qcore::image::test_support::srgb_identity_trc_tags;
using qcore::image::test_support::tag_spec;

std::span<const std::byte> as_span(const std::vector<std::byte>& bytes) {
  return std::span<const std::byte>(bytes.data(), bytes.size());
}

pixel_buffer make_buffer(pixel_format format, image_dimensions dimensions,
                         const std::vector<std::uint8_t>& raw) {
  std::vector<std::byte> bytes(raw.size());
  std::memcpy(bytes.data(), raw.data(), raw.size());
  auto buffer = pixel_buffer::from_bytes(format, dimensions, bytes);
  if (!buffer.has_value()) {
    ADD_FAILURE() << "make_buffer: " << buffer.error().to_string();
    auto fallback = pixel_buffer::create(format, image_dimensions{1, 1});
    return std::move(fallback).take_value();
  }
  return std::move(buffer).take_value();
}

std::vector<std::uint8_t> u16_bytes(
    const std::vector<std::uint32_t>& values) {
  std::vector<std::uint8_t> raw;
  for (const std::uint32_t value : values) {
    raw.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    raw.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
  }
  return raw;
}

std::uint32_t u16_at(const pixel_buffer& buffer, std::size_t offset) {
  return std::to_integer<std::uint32_t>(buffer.bytes()[offset]) |
         (std::to_integer<std::uint32_t>(buffer.bytes()[offset + 1])
          << 8U);
}

colour_profile adobe_profile() {
  const std::vector<std::byte> bytes =
      build_profile(adobe_rgb_tags(), profile_options{});
  auto profile = colour_profile::from_icc(as_span(bytes));
  if (!profile.has_value()) {
    ADD_FAILURE() << "adobe_profile: " << profile.error().to_string();
    return colour_profile::srgb();
  }
  return std::move(profile).take_value();
}

TEST(ImageColour, SrgbTransferKnownValues) {
  const colour_profile srgb = colour_profile::srgb();
  EXPECT_NEAR(srgb.transfer(0).linearise(0.5), 0.21404114, 1e-6);
  EXPECT_NEAR(srgb.transfer(0).linearise(0.0), 0.0, 1e-12);
  EXPECT_NEAR(srgb.transfer(0).linearise(1.0), 1.0, 1e-12);
  const std::array<double, 5> values = {0.01, 0.04045, 0.25, 0.5, 1.0};
  for (const double value : values) {
    // 1e-7, not 1e-9: the sRGB breakpoint constants are rounded in
    // the specification (0.04045 / 12.92 != 0.0031308 exactly), so
    // the round trip at the breakpoint itself differs by ~3e-8.
    EXPECT_NEAR(srgb.transfer(0).encode(srgb.transfer(0).linearise(value)),
                value, 1e-7)
        << "value " << value;
  }
  // Matrix columns sum to the D50 white point.
  const auto& matrix = srgb.matrix_to_xyz();
  EXPECT_NEAR(matrix.m[0][0] + matrix.m[0][1] + matrix.m[0][2],
              srgb.white_point().x, 1e-3);
  EXPECT_NEAR(matrix.m[1][0] + matrix.m[1][1] + matrix.m[1][2],
              srgb.white_point().y, 1e-3);
}

TEST(ImageColour, IdentityTransformIsBitExact) {
  const colour_profile srgb = colour_profile::srgb();
  const auto transform = colour_transform::create(srgb, srgb);
  ASSERT_TRUE(transform.has_value()) << transform.error().to_string();
  EXPECT_TRUE(transform.value().is_identity());
  // Includes a malformed premultiplied pixel and a zero-alpha pixel:
  // the identity skip must not unpremultiply and repremultiply them.
  const pixel_buffer source = make_buffer(
      pixel_format::rgba16_unorm_premul, image_dimensions{2, 1},
      u16_bytes({60000, 100, 200, 30000, 5000, 6000, 7000, 0}));
  const auto applied =
      transform.value().apply(source, pixel_format::rgba16_unorm_premul);
  ASSERT_TRUE(applied.has_value()) << applied.error().to_string();
  EXPECT_TRUE(applied.value() == source);
  const rgba_f pixel =
      transform.value().apply_pixel(rgba_f{0.25, 0.5, 0.75, 0.5});
  EXPECT_DOUBLE_EQ(pixel.r, 0.25);
  EXPECT_DOUBLE_EQ(pixel.g, 0.5);
  EXPECT_DOUBLE_EQ(pixel.b, 0.75);
  EXPECT_DOUBLE_EQ(pixel.a, 0.5);
}

TEST(ImageColour, IdentityAcrossFormatsEqualsPlainConversion) {
  const colour_profile srgb = colour_profile::srgb();
  const auto transform = colour_transform::create(srgb, srgb);
  ASSERT_TRUE(transform.has_value());
  const pixel_buffer source = make_buffer(
      pixel_format::rgba8_unorm_straight, image_dimensions{2, 1},
      {200, 100, 50, 128, 10, 20, 30, 255});
  const auto applied =
      transform.value().apply(source, qcore::image::kWorkingFormat);
  const auto converted =
      qcore::image::convert(source, qcore::image::kWorkingFormat);
  ASSERT_TRUE(applied.has_value()) << applied.error().to_string();
  ASSERT_TRUE(converted.has_value()) << converted.error().to_string();
  EXPECT_TRUE(applied.value() == converted.value());
}

TEST(ImageColour, SameProfileBytesGiveIdentity) {
  const std::vector<std::byte> bytes =
      build_profile(adobe_rgb_tags(), profile_options{});
  const auto first = colour_profile::from_icc(as_span(bytes));
  const auto second = colour_profile::from_icc(as_span(bytes));
  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  const auto transform =
      colour_transform::create(first.value(), second.value());
  ASSERT_TRUE(transform.has_value());
  EXPECT_TRUE(transform.value().is_identity());
  const auto different =
      colour_transform::create(first.value(), colour_profile::srgb());
  ASSERT_TRUE(different.has_value());
  EXPECT_FALSE(different.value().is_identity());
}

TEST(ImageColour, ComposedMatrixKnownVector) {
  // Identity transfer curves on both sides isolate steps 3-4: the
  // composed matrix maps Adobe red to the hand-computed sRGB linear
  // value (out of gamut above 1, returned unclamped).
  const std::vector<std::byte> adobe_bytes =
      build_profile(adobe_identity_trc_tags(), profile_options{});
  const std::vector<std::byte> srgb_bytes =
      build_profile(srgb_identity_trc_tags(), profile_options{});
  const auto adobe = colour_profile::from_icc(as_span(adobe_bytes));
  const auto srgb = colour_profile::from_icc(as_span(srgb_bytes));
  ASSERT_TRUE(adobe.has_value()) << adobe.error().to_string();
  ASSERT_TRUE(srgb.has_value()) << srgb.error().to_string();
  const auto transform =
      colour_transform::create(adobe.value(), srgb.value());
  ASSERT_TRUE(transform.has_value()) << transform.error().to_string();
  EXPECT_FALSE(transform.value().is_identity());
  const rgba_f red = transform.value().apply_pixel(rgba_f{1, 0, 0, 1});
  EXPECT_NEAR(red.r, 1.3982553, 1e-4);
  EXPECT_NEAR(red.g, 0.0000209, 1e-4);
  EXPECT_NEAR(red.b, 0.0000141, 1e-4);
  EXPECT_DOUBLE_EQ(red.a, 1.0);
  EXPECT_GT(red.r, 1.15);
  // White maps to white: both matrices share the D50 white point.
  const rgba_f white = transform.value().apply_pixel(rgba_f{1, 1, 1, 1});
  EXPECT_NEAR(white.r, 1.0, 1e-3);
  EXPECT_NEAR(white.g, 1.0, 1e-3);
  EXPECT_NEAR(white.b, 1.0, 1e-3);
  const rgba_f black = transform.value().apply_pixel(rgba_f{0, 0, 0, 0});
  EXPECT_DOUBLE_EQ(black.r, 0.0);
  EXPECT_DOUBLE_EQ(black.g, 0.0);
  EXPECT_DOUBLE_EQ(black.b, 0.0);
}

TEST(ImageColour, TransferSwapKnownVector) {
  // Same matrix on both sides isolates steps 2 and 5: gamma 2.2
  // (stored as 563/256) into the sRGB parametric curve.
  std::vector<tag_spec> gamma_tags = srgb_identity_trc_tags();
  std::vector<tag_spec> para_tags = srgb_identity_trc_tags();
  for (tag_spec& tag : gamma_tags) {
    if (tag.signature == "rTRC" || tag.signature == "gTRC" ||
        tag.signature == "bTRC") {
      tag.data = qcore::image::test_support::curv_gamma_tag(2.2);
    }
  }
  for (tag_spec& tag : para_tags) {
    if (tag.signature == "rTRC" || tag.signature == "gTRC" ||
        tag.signature == "bTRC") {
      tag.data = qcore::image::test_support::para_srgb_tag();
    }
  }
  const std::vector<std::byte> gamma_bytes =
      build_profile(gamma_tags, profile_options{});
  const std::vector<std::byte> para_bytes =
      build_profile(para_tags, profile_options{});
  const auto gamma_profile = colour_profile::from_icc(as_span(gamma_bytes));
  const auto para_profile = colour_profile::from_icc(as_span(para_bytes));
  ASSERT_TRUE(gamma_profile.has_value()) << gamma_profile.error().to_string();
  ASSERT_TRUE(para_profile.has_value()) << para_profile.error().to_string();
  const auto transform =
      colour_transform::create(gamma_profile.value(), para_profile.value());
  ASSERT_TRUE(transform.has_value()) << transform.error().to_string();
  const rgba_f gray =
      transform.value().apply_pixel(rgba_f{0.5, 0.5, 0.5, 1.0});
  EXPECT_NEAR(gray.r, 0.5039885, 1e-4);
  EXPECT_NEAR(gray.g, 0.5039885, 1e-4);
  EXPECT_NEAR(gray.b, 0.5039885, 1e-4);
}

TEST(ImageColour, GateUntagged8BitReachesCanonicalFormat) {
  const pixel_buffer source = make_buffer(
      pixel_format::rgba8_unorm_straight, image_dimensions{2, 1},
      {200, 100, 50, 128, 255, 0, 0, 255});
  const profiled_image image = profiled_image::untagged(source);
  EXPECT_TRUE(image.profile_assumed_srgb());
  EXPECT_TRUE(image.access().profile_assumed_srgb);
  EXPECT_EQ(image.access().profile.description(), "sRGB IEC61966-2.1");
  const auto working = qcore::image::transform_image(
      image, colour_profile::srgb(), qcore::image::kWorkingFormat);
  ASSERT_TRUE(working.has_value()) << working.error().to_string();
  EXPECT_EQ(working.value().format(),
            pixel_format::rgba16_unorm_premul);
  // Untagged means sRGB in, sRGB out: the identity transform, so the
  // result equals the plain format conversion bit for bit.
  const auto converted =
      qcore::image::convert(source, qcore::image::kWorkingFormat);
  ASSERT_TRUE(converted.has_value());
  EXPECT_TRUE(working.value() == converted.value());
}

TEST(ImageColour, GateTagged16BitReachesCanonicalFormat) {
  const std::vector<std::byte> profile_bytes =
      build_profile(adobe_rgb_tags(), profile_options{});
  const pixel_buffer source = make_buffer(
      pixel_format::rgba16_unorm_straight, image_dimensions{2, 1},
      u16_bytes({32768, 32768, 32768, 65535, 65535, 0, 0, 65535}));
  const auto image =
      profiled_image::create(source, as_span(profile_bytes));
  ASSERT_TRUE(image.has_value()) << image.error().to_string();
  EXPECT_FALSE(image.value().profile_assumed_srgb());
  EXPECT_FALSE(image.value().access().profile_assumed_srgb);
  const auto working = qcore::image::transform_image(
      image.value(), colour_profile::srgb(),
      qcore::image::kWorkingFormat);
  ASSERT_TRUE(working.has_value()) << working.error().to_string();
  EXPECT_EQ(working.value().format(),
            pixel_format::rgba16_unorm_premul);
  // Neutral Adobe gray: only the transfer functions differ, so the
  // channels land together near the hand-computed value.
  EXPECT_NEAR(static_cast<double>(u16_at(working.value(), 0)), 33027.0,
              3.0);
  EXPECT_NEAR(static_cast<double>(u16_at(working.value(), 2)), 33032.0,
              3.0);
  EXPECT_NEAR(static_cast<double>(u16_at(working.value(), 4)), 33026.0,
              3.0);
  EXPECT_EQ(u16_at(working.value(), 6), 65535U);
  // Adobe red is out of sRGB gamut: red clamps at quantization, the
  // small green and blue residuals match the hand computation.
  EXPECT_EQ(u16_at(working.value(), 8), 65535U);
  EXPECT_NEAR(static_cast<double>(u16_at(working.value(), 10)), 18.0,
              2.0);
  EXPECT_NEAR(static_cast<double>(u16_at(working.value(), 12)), 12.0,
              2.0);
  EXPECT_EQ(u16_at(working.value(), 14), 65535U);
}

TEST(ImageColour, TaggedCreateRefusesBadProfileInsteadOfAssuming) {
  std::vector<std::byte> profile_bytes =
      build_profile(adobe_rgb_tags(), profile_options{});
  profile_bytes[36] = std::byte{'x'};
  const pixel_buffer source = make_buffer(
      pixel_format::rgba8_unorm_straight, image_dimensions{1, 1},
      {1, 2, 3, 255});
  const auto image =
      profiled_image::create(source, as_span(profile_bytes));
  ASSERT_FALSE(image.has_value());
  EXPECT_EQ(image.error().code,
            qcore::image::errors::kImageProfileBadSignature);
}

TEST(ImageColour, ApplyPreservesDimensionsAndAlpha) {
  const colour_profile adobe = adobe_profile();
  const auto transform =
      colour_transform::create(adobe, colour_profile::srgb());
  ASSERT_TRUE(transform.has_value());
  const pixel_buffer source = make_buffer(
      pixel_format::rgba8_unorm_premul, image_dimensions{4, 3},
      {10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120, 130, 140, 150,
       160, 170, 180, 190, 200, 210, 220, 230, 240, 5, 15, 25, 35, 45,
       55, 65, 75, 85, 95, 105, 115, 125, 135, 145, 155, 165, 175, 185,
       195, 205, 215, 225, 235});
  const auto applied =
      transform.value().apply(source, pixel_format::rgba8_unorm_premul);
  ASSERT_TRUE(applied.has_value()) << applied.error().to_string();
  EXPECT_EQ(applied.value().dimensions(), (image_dimensions{4, 3}));
  for (std::size_t pixel = 0; pixel < 12; ++pixel) {
    EXPECT_EQ(std::to_integer<std::uint32_t>(
                  applied.value().bytes()[pixel * 4 + 3]),
              std::to_integer<std::uint32_t>(
                  source.bytes()[pixel * 4 + 3]))
        << "pixel " << pixel;
  }
}

TEST(ImageColour, ApplyToGrayDestination) {
  const colour_profile adobe = adobe_profile();
  const auto transform =
      colour_transform::create(adobe, colour_profile::srgb());
  ASSERT_TRUE(transform.has_value());
  const pixel_buffer source = make_buffer(
      pixel_format::rgba16_unorm_straight, image_dimensions{1, 1},
      u16_bytes({32768, 32768, 32768, 65535}));
  const auto applied =
      transform.value().apply(source, pixel_format::gray16_unorm);
  ASSERT_TRUE(applied.has_value()) << applied.error().to_string();
  EXPECT_EQ(applied.value().format(), pixel_format::gray16_unorm);
  EXPECT_NEAR(static_cast<double>(u16_at(applied.value(), 0)), 33027.0,
              6.0);
}

TEST(ImageColour, TransferRoundTripsAcrossKinds) {
  const colour_profile adobe = adobe_profile();
  const std::array<double, 5> values = {0.01, 0.25, 0.5, 0.75, 1.0};
  for (const double value : values) {
    EXPECT_NEAR(adobe.transfer(0).encode(adobe.transfer(0).linearise(value)),
                value, 1e-9)
        << "gamma value " << value;
  }
  std::vector<tag_spec> tags = adobe_rgb_tags();
  for (tag_spec& tag : tags) {
    if (tag.signature == "rTRC" || tag.signature == "gTRC" ||
        tag.signature == "bTRC") {
      tag.data = qcore::image::test_support::curv_table_tag(
          {0.0, 0.05, 0.2, 0.45, 0.7, 0.9, 1.0});
    }
  }
  const std::vector<std::byte> bytes =
      build_profile(tags, profile_options{});
  const auto table_profile = colour_profile::from_icc(as_span(bytes));
  ASSERT_TRUE(table_profile.has_value())
      << table_profile.error().to_string();
  for (const double value : values) {
    EXPECT_NEAR(table_profile.value().transfer(0).encode(
                    table_profile.value().transfer(0).linearise(value)),
                value, 1e-9)
        << "table value " << value;
  }
}

}  // namespace
