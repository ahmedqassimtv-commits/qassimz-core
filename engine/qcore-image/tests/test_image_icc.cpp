// qcore-image portable ICC reader tests (ORDER 55 rule 37c): a v4
// tag table parses, a v2 profile parses, and every malformed class
// returns its own named code.
#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "icc_profile_builder.hpp"
#include "qcore/image/colour.hpp"
#include "qcore/image/errors.hpp"

namespace {

using qcore::image::colour_profile;
using qcore::image::icc_tag_data;
using qcore::image::parse_icc_profile;
using qcore::image::test_support::adobe_rgb_tags;
using qcore::image::test_support::build_profile;
using qcore::image::test_support::profile_options;
using qcore::image::test_support::tag_spec;

std::span<const std::byte> as_span(const std::vector<std::byte>& bytes) {
  return std::span<const std::byte>(bytes.data(), bytes.size());
}

struct u32_patch {
  std::size_t offset = 0;
  std::uint32_t value = 0;
};

void patch_u32_be(std::vector<std::byte>& bytes, u32_patch patch) {
  bytes[patch.offset] =
      static_cast<std::byte>((patch.value >> 24U) & 0xFFU);
  bytes[patch.offset + 1] =
      static_cast<std::byte>((patch.value >> 16U) & 0xFFU);
  bytes[patch.offset + 2] =
      static_cast<std::byte>((patch.value >> 8U) & 0xFFU);
  bytes[patch.offset + 3] = static_cast<std::byte>(patch.value & 0xFFU);
}

std::vector<std::byte> adobe_v4() {
  return build_profile(adobe_rgb_tags(), profile_options{});
}

TEST(ImageIcc, ParsesV4TagTable) {
  const std::vector<std::byte> profile = adobe_v4();
  const auto parsed = parse_icc_profile(as_span(profile));
  ASSERT_TRUE(parsed.has_value()) << parsed.error().to_string();
  EXPECT_EQ(parsed.value().declared_size, profile.size());
  EXPECT_EQ(parsed.value().version_major, 4U);
  EXPECT_EQ(parsed.value().version_minor, 3U);
  EXPECT_EQ(std::string(parsed.value().device_class.data(), 4), "mntr");
  EXPECT_EQ(std::string(parsed.value().colour_space.data(), 4), "RGB ");
  EXPECT_EQ(std::string(parsed.value().pcs.data(), 4), "XYZ ");
  EXPECT_EQ(parsed.value().tags.size(), adobe_rgb_tags().size());
  const auto red = icc_tag_data(as_span(profile), parsed.value(), "rXYZ");
  ASSERT_TRUE(red.has_value()) << red.error().to_string();
  EXPECT_EQ(red.value().size(), 20U);
  EXPECT_EQ(std::string(
                reinterpret_cast<const char*>(red.value().data()), 4),
            "XYZ ");
}

TEST(ImageIcc, ParsesV2Profile) {
  profile_options options{};
  options.version_major_byte = 0x02;
  options.version_minor_byte = 0x10;
  std::vector<tag_spec> tags = adobe_rgb_tags();
  for (tag_spec& tag : tags) {
    if (tag.signature == "desc") {
      tag.data =
          qcore::image::test_support::desc_ascii_tag("Adobe RGB (1998)");
    }
  }
  const std::vector<std::byte> profile = build_profile(tags, options);
  const auto parsed = parse_icc_profile(as_span(profile));
  ASSERT_TRUE(parsed.has_value()) << parsed.error().to_string();
  EXPECT_EQ(parsed.value().version_major, 2U);
  const auto built = colour_profile::from_icc(as_span(profile));
  ASSERT_TRUE(built.has_value()) << built.error().to_string();
  EXPECT_EQ(built.value().description(), "Adobe RGB (1998)");
}

TEST(ImageIcc, TruncatedHeaderIsRefused) {
  std::vector<std::byte> profile = adobe_v4();
  profile.resize(100);
  const auto parsed = parse_icc_profile(as_span(profile));
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code,
            qcore::image::errors::kImageProfileTruncated);
  const auto empty = parse_icc_profile(std::span<const std::byte>{});
  ASSERT_FALSE(empty.has_value());
  EXPECT_EQ(empty.error().code,
            qcore::image::errors::kImageProfileTruncated);
}

TEST(ImageIcc, BadSignatureIsRefused) {
  std::vector<std::byte> profile = adobe_v4();
  profile[36] = std::byte{'x'};
  const auto parsed = parse_icc_profile(as_span(profile));
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code,
            qcore::image::errors::kImageProfileBadSignature);
  EXPECT_EQ(parsed.error().category, "qcore.image");
}

TEST(ImageIcc, DeclaredSizeLargerThanBytesIsRefused) {
  std::vector<std::byte> profile = adobe_v4();
  patch_u32_be(profile,
               u32_patch{0, static_cast<std::uint32_t>(
                                profile.size() + 100)});
  const auto parsed = parse_icc_profile(as_span(profile));
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code,
            qcore::image::errors::kImageProfileSizeMismatch);
}

TEST(ImageIcc, DeclaredSizeSmallerThanHeaderIsRefused) {
  std::vector<std::byte> profile = adobe_v4();
  patch_u32_be(profile, u32_patch{0, 100});
  const auto parsed = parse_icc_profile(as_span(profile));
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code,
            qcore::image::errors::kImageProfileSizeMismatch);
}

TEST(ImageIcc, TagOffsetPastEndIsRefused) {
  std::vector<std::byte> profile = adobe_v4();
  // First tag entry: signature at 132, offset at 136.
  patch_u32_be(profile,
               u32_patch{136, static_cast<std::uint32_t>(
                                  profile.size() + 16)});
  const auto parsed = parse_icc_profile(as_span(profile));
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code,
            qcore::image::errors::kImageProfileTagOutOfBounds);
}

TEST(ImageIcc, TagTablePastEndIsRefusedAsTruncated) {
  std::vector<std::byte> profile = adobe_v4();
  patch_u32_be(profile, u32_patch{128, 1000});
  const auto parsed = parse_icc_profile(as_span(profile));
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code,
            qcore::image::errors::kImageProfileTruncated);
}

TEST(ImageIcc, UnsupportedVersionIsRefused) {
  std::vector<std::byte> profile = adobe_v4();
  profile[8] = std::byte{0x05};
  const auto parsed = parse_icc_profile(as_span(profile));
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code,
            qcore::image::errors::kImageProfileUnsupportedVersion);
}

TEST(ImageIcc, OversizedProfileIsRefusedBeforeParsing) {
  const std::vector<std::byte> profile(
      qcore::image::kIccMaxProfileBytes + 1, std::byte{0});
  const auto parsed = parse_icc_profile(as_span(profile));
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code,
            qcore::image::errors::kImageProfileTooLarge);
}

TEST(ImageIcc, MissingTagLookupIsNamed) {
  const std::vector<std::byte> profile = adobe_v4();
  const auto parsed = parse_icc_profile(as_span(profile));
  ASSERT_TRUE(parsed.has_value());
  const auto missing = icc_tag_data(as_span(profile), parsed.value(), "zzzz");
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code,
            qcore::image::errors::kImageProfileMissingTag);
}

TEST(ImageIcc, RawTagBytesAreReturned) {
  const std::vector<std::byte> profile = adobe_v4();
  const auto parsed = parse_icc_profile(as_span(profile));
  ASSERT_TRUE(parsed.has_value());
  const auto copyright =
      icc_tag_data(as_span(profile), parsed.value(), "cprt");
  ASSERT_TRUE(copyright.has_value()) << copyright.error().to_string();
  EXPECT_EQ(std::string(
                reinterpret_cast<const char*>(copyright.value().data()), 4),
            "text");
  const auto description =
      icc_tag_data(as_span(profile), parsed.value(), "desc");
  ASSERT_TRUE(description.has_value()) << description.error().to_string();
  EXPECT_EQ(std::string(
                reinterpret_cast<const char*>(description.value().data()),
                4),
            "mluc");
}

TEST(ImageIcc, FromIccBuildsAdobeProfile) {
  const std::vector<std::byte> profile = adobe_v4();
  const auto built = colour_profile::from_icc(as_span(profile));
  ASSERT_TRUE(built.has_value()) << built.error().to_string();
  EXPECT_EQ(built.value().description(), "Adobe RGB (1998)");
  EXPECT_NEAR(built.value().white_point().x, 0.9642, 1e-4);
  EXPECT_NEAR(built.value().white_point().y, 1.0, 1e-4);
  EXPECT_NEAR(built.value().white_point().z, 0.8249, 1e-4);
  const auto& matrix = built.value().matrix_to_xyz();
  EXPECT_NEAR(matrix.m[0][0], 0.60974, 1e-4);
  EXPECT_NEAR(matrix.m[1][0], 0.31111, 1e-4);
  EXPECT_NEAR(matrix.m[2][2], 0.74457, 1e-4);
  // Column sums land on the white point within fixed-point rounding.
  EXPECT_NEAR(matrix.m[0][0] + matrix.m[0][1] + matrix.m[0][2], 0.9642,
              1e-3);
  EXPECT_NEAR(matrix.m[1][0] + matrix.m[1][1] + matrix.m[1][2], 1.0,
              1e-3);
  EXPECT_EQ(built.value().transfer(0).kind,
            qcore::image::transfer_kind::gamma);
  EXPECT_DOUBLE_EQ(built.value().transfer(0).gamma, 563.0 / 256.0);
}

TEST(ImageIcc, FromIccMissingMatrixTagIsNamed) {
  std::vector<tag_spec> tags;
  for (const tag_spec& tag : adobe_rgb_tags()) {
    if (tag.signature != "bXYZ") {
      tags.push_back(tag);
    }
  }
  const std::vector<std::byte> profile =
      build_profile(tags, profile_options{});
  const auto built = colour_profile::from_icc(as_span(profile));
  ASSERT_FALSE(built.has_value());
  EXPECT_EQ(built.error().code,
            qcore::image::errors::kImageProfileMissingTag);
}

TEST(ImageIcc, FromIccLutOnlyProfileIsUnsupported) {
  const std::vector<tag_spec> tags = {
      {"desc", qcore::image::test_support::mluc_tag("LUT profile")},
      {"wtpt", qcore::image::test_support::xyz_tag(0.9642, 1.0, 0.8249)},
      {"A2B0", qcore::image::test_support::text_tag("lut-bytes")},
  };
  const std::vector<std::byte> profile =
      build_profile(tags, profile_options{});
  const auto built = colour_profile::from_icc(as_span(profile));
  ASSERT_FALSE(built.has_value());
  EXPECT_EQ(built.error().code,
            qcore::image::errors::kImageProfileUnsupported);
}

TEST(ImageIcc, FromIccNonRgbSpaceIsUnsupported) {
  profile_options options{};
  options.colour_space = "CMYK";
  const std::vector<std::byte> profile =
      build_profile(adobe_rgb_tags(), options);
  const auto built = colour_profile::from_icc(as_span(profile));
  ASSERT_FALSE(built.has_value());
  EXPECT_EQ(built.error().code,
            qcore::image::errors::kImageProfileUnsupported);
}

TEST(ImageIcc, FromIccBadTrcTypeIsInvalidTagData) {
  std::vector<tag_spec> tags = adobe_rgb_tags();
  for (tag_spec& tag : tags) {
    if (tag.signature == "rTRC") {
      tag.data = qcore::image::test_support::text_tag("not-a-curve");
    }
  }
  const std::vector<std::byte> profile =
      build_profile(tags, profile_options{});
  const auto built = colour_profile::from_icc(as_span(profile));
  ASSERT_FALSE(built.has_value());
  EXPECT_EQ(built.error().code,
            qcore::image::errors::kImageProfileInvalidTagData);
}

TEST(ImageIcc, FromIccParametricSrgbCurve) {
  std::vector<tag_spec> tags = adobe_rgb_tags();
  for (tag_spec& tag : tags) {
    if (tag.signature == "rTRC" || tag.signature == "gTRC" ||
        tag.signature == "bTRC") {
      tag.data = qcore::image::test_support::para_srgb_tag();
    }
  }
  const std::vector<std::byte> profile =
      build_profile(tags, profile_options{});
  const auto built = colour_profile::from_icc(as_span(profile));
  ASSERT_TRUE(built.has_value()) << built.error().to_string();
  EXPECT_EQ(built.value().transfer(0).kind,
            qcore::image::transfer_kind::parametric);
  EXPECT_NEAR(built.value().transfer(0).linearise(0.5), 0.214045, 1e-4);
  EXPECT_NEAR(built.value().transfer(0).encode(0.214045), 0.5, 1e-3);
}

TEST(ImageIcc, FromIccTableCurveRoundTrips) {
  std::vector<tag_spec> tags = adobe_rgb_tags();
  for (tag_spec& tag : tags) {
    if (tag.signature == "rTRC" || tag.signature == "gTRC" ||
        tag.signature == "bTRC") {
      tag.data = qcore::image::test_support::curv_table_tag(
          {0.0, 0.25, 0.5, 0.75, 1.0});
    }
  }
  const std::vector<std::byte> profile =
      build_profile(tags, profile_options{});
  const auto built = colour_profile::from_icc(as_span(profile));
  ASSERT_TRUE(built.has_value()) << built.error().to_string();
  const auto& curve = built.value().transfer(0);
  EXPECT_EQ(curve.kind, qcore::image::transfer_kind::table);
  // Table entries are stored as u16/65535: 0.5 is stored as
  // 32768/65535, so the exact expectations carry that quantization.
  EXPECT_DOUBLE_EQ(curve.linearise(0.5), 32768.0 / 65535.0);
  EXPECT_NEAR(curve.linearise(0.625), 40959.5 / 65535.0, 1e-12);
  EXPECT_NEAR(curve.encode(0.625), 0.625, 1e-5);
  EXPECT_NEAR(curve.encode(curve.linearise(0.3)), 0.3, 1e-9);
}

TEST(ImageIcc, FromIccNonMonotonicTableIsRefused) {
  std::vector<tag_spec> tags = adobe_rgb_tags();
  for (tag_spec& tag : tags) {
    if (tag.signature == "rTRC") {
      tag.data = qcore::image::test_support::curv_table_tag(
          {0.0, 0.9, 0.1, 1.0});
    }
  }
  const std::vector<std::byte> profile =
      build_profile(tags, profile_options{});
  const auto built = colour_profile::from_icc(as_span(profile));
  ASSERT_FALSE(built.has_value());
  EXPECT_EQ(built.error().code,
            qcore::image::errors::kImageProfileInvalidTagData);
}

TEST(ImageIcc, FromIccSingularMatrixIsRefused) {
  std::vector<tag_spec> tags = adobe_rgb_tags();
  for (tag_spec& tag : tags) {
    if (tag.signature == "gXYZ" || tag.signature == "bXYZ") {
      tag.data =
          qcore::image::test_support::xyz_tag(0.60974, 0.31111, 0.01947);
    }
  }
  const std::vector<std::byte> profile =
      build_profile(tags, profile_options{});
  const auto built = colour_profile::from_icc(as_span(profile));
  ASSERT_FALSE(built.has_value());
  EXPECT_EQ(built.error().code,
            qcore::image::errors::kImageProfileInvalidTagData);
}

}  // namespace
