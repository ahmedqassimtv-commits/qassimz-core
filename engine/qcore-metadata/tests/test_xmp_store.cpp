#include <gtest/gtest.h>

#include <string>

#include "qcore/metadata/xmp_store.hpp"

namespace {

TEST(MetadataXmp, ValidatesNamespacedKeys) {
  EXPECT_TRUE(qcore::metadata::is_valid_xmp_key("dc:creator"));
  EXPECT_TRUE(qcore::metadata::is_valid_xmp_key("exif:Exposure_Time"));
  EXPECT_TRUE(qcore::metadata::is_valid_xmp_key("qassimz:project-id"));

  EXPECT_FALSE(qcore::metadata::is_valid_xmp_key(""));
  EXPECT_FALSE(qcore::metadata::is_valid_xmp_key("no_namespace"));
  EXPECT_FALSE(qcore::metadata::is_valid_xmp_key(":missing_prefix"));
  EXPECT_FALSE(qcore::metadata::is_valid_xmp_key("missing_name:"));
  EXPECT_FALSE(qcore::metadata::is_valid_xmp_key("a:b:c"));
  EXPECT_FALSE(qcore::metadata::is_valid_xmp_key("dc:bad key"));
}

TEST(MetadataXmp, EnforcesRatingBoundsAndColorLabels) {
  qcore::metadata::xmp_packet pkt;
  ASSERT_TRUE(pkt.set_rating(5U).has_value());
  EXPECT_EQ(pkt.rating(), 5U);

  auto bad = pkt.set_rating(6U);
  ASSERT_FALSE(bad.has_value());
  EXPECT_EQ(bad.error().code, qcore::metadata::errors::kMetadataInvalidRating);

  pkt.set_label(qcore::metadata::color_label::purple);
  EXPECT_EQ(qcore::metadata::to_string(pkt.label()), "purple");

  auto lbl = qcore::metadata::parse_color_label("green");
  ASSERT_TRUE(lbl.has_value());
  EXPECT_EQ(lbl.value(), qcore::metadata::color_label::green);

  auto bad_lbl = qcore::metadata::parse_color_label("magenta");
  ASSERT_FALSE(bad_lbl.has_value());
  EXPECT_EQ(bad_lbl.error().code,
            qcore::metadata::errors::kMetadataInvalidLabel);
}

TEST(MetadataXmp, DeduplicatesAndRemovesKeywords) {
  qcore::metadata::xmp_packet pkt;
  ASSERT_TRUE(pkt.add_keyword("portrait").has_value());
  ASSERT_TRUE(pkt.add_keyword("studio").has_value());
  ASSERT_TRUE(pkt.add_keyword("portrait").has_value());
  EXPECT_EQ(pkt.keywords().size(), 2U);

  EXPECT_FALSE(pkt.add_keyword("").has_value());
  EXPECT_TRUE(pkt.remove_keyword("portrait"));
  EXPECT_FALSE(pkt.remove_keyword("portrait"));
  ASSERT_EQ(pkt.keywords().size(), 1U);
  EXPECT_EQ(pkt.keywords()[0], "studio");
}

TEST(MetadataXmp, SetsGetsAndRemovesProperties) {
  qcore::metadata::xmp_packet pkt;
  ASSERT_TRUE(pkt.set_property("dc:creator", "Ahmed Qassim").has_value());
  EXPECT_EQ(pkt.get_property("dc:creator").value_or(""), "Ahmed Qassim");
  EXPECT_FALSE(pkt.get_property("dc:title").has_value());

  auto bad = pkt.set_property("invalid", "val");
  ASSERT_FALSE(bad.has_value());
  EXPECT_EQ(bad.error().code, qcore::metadata::errors::kMetadataInvalidKey);

  EXPECT_TRUE(pkt.remove_property("dc:creator"));
  EXPECT_FALSE(pkt.remove_property("dc:creator"));
}

TEST(MetadataXmp, RoundTripsPacketThroughJson) {
  qcore::metadata::xmp_packet src;
  ASSERT_TRUE(src.set_rating(4U).has_value());
  src.set_label(qcore::metadata::color_label::blue);
  ASSERT_TRUE(src.add_keyword("raw").has_value());
  ASSERT_TRUE(src.add_keyword("hdr").has_value());
  ASSERT_TRUE(src.set_property("dc:creator", "QASSIMZ").has_value());
  ASSERT_TRUE(src.set_property("exif:ISO", "400").has_value());

  const std::string encoded = src.to_json();
  auto decoded = qcore::metadata::xmp_packet::from_json(encoded);
  ASSERT_TRUE(decoded.has_value()) << decoded.error().to_string();

  const auto& dst = decoded.value();
  EXPECT_EQ(dst.rating(), 4U);
  EXPECT_EQ(dst.label(), qcore::metadata::color_label::blue);
  ASSERT_EQ(dst.keywords().size(), 2U);
  EXPECT_EQ(dst.keywords()[0], "raw");
  EXPECT_EQ(dst.keywords()[1], "hdr");
  EXPECT_EQ(dst.get_property("dc:creator").value_or(""), "QASSIMZ");
  EXPECT_EQ(dst.get_property("exif:ISO").value_or(""), "400");
}

TEST(MetadataXmp, RejectsMalformedAndOutOfRangeJson) {
  EXPECT_FALSE(qcore::metadata::xmp_packet::from_json("{corrupt").has_value());
  EXPECT_FALSE(
      qcore::metadata::xmp_packet::from_json(R"({"rating":9})").has_value());
  EXPECT_FALSE(
      qcore::metadata::xmp_packet::from_json(R"({"label":"cyan"})").has_value());
  EXPECT_FALSE(
      qcore::metadata::xmp_packet::from_json(R"({"properties":{"bad":"v"}})")
          .has_value());
}

}  // namespace
