// Portable tests for Krita (.kra) and GIMP XCF (.xcf) codecs (ORDER 56 Commit 7).
#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <vector>

#include "image_test_util.hpp"
#include "qcore/image/decode.hpp"
#include "qcore/image/document.hpp"
#include "qcore/image/format_errors.hpp"
#include "qcore/image/kra_xcf.hpp"

namespace {

using qcore::image::bit_depth;
using qcore::image::blend_mode;
using qcore::image::color_mode;
using qcore::image::decode_kra;
using qcore::image::decode_xcf;
using qcore::image::encode_kra;
using qcore::image::encode_xcf;
using qcore::image::format_id;
using qcore::image::image_document;
using qcore::image::layer;
using qcore::image::layer_kind;
using qcore::image::preserved_block;

TEST(ImageKraXcf, KritaRoundTripEditAndPreserveExtraEntry) {
  image_document doc;
  doc.width = 4;
  doc.height = 4;
  doc.mode = color_mode::rgb;
  doc.depth = bit_depth::bits8;

  layer grp;
  grp.kind = layer_kind::group;
  grp.name = "SketchGroup";
  layer paint;
  paint.kind = layer_kind::raster;
  paint.name = "Paint1";
  paint.opacity = 210;
  paint.blend = blend_mode::screen;
  paint.width = 4;
  paint.height = 4;
  paint.channel_count = 4;
  paint.pixels.assign(std::size_t{4} * 4U * 4U, 0x99U);
  grp.children.push_back(paint);
  doc.layers.push_back(grp);
  doc.add_preserved_block(
      preserved_block{"annotations/note.txt", "kra_entry", {'o', 'k'}});

  auto enc = encode_kra(doc);
  ASSERT_TRUE(enc.has_value()) << enc.error().to_string();
  auto opened = decode_kra(enc.value());
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  EXPECT_EQ(opened.value().source_format, format_id::kra);

  auto edited = std::move(opened).take_value();
  auto* p1 = edited.find_layer_by_name("Paint1");
  ASSERT_NE(p1, nullptr);
  p1->opacity = 111;
  auto enc2 = encode_kra(edited);
  ASSERT_TRUE(enc2.has_value());
  auto reopened = decode_kra(enc2.value());
  ASSERT_TRUE(reopened.has_value());
  const auto* p2 = reopened.value().find_layer_by_name("Paint1");
  ASSERT_NE(p2, nullptr);
  EXPECT_EQ(p2->opacity, 111U);
  EXPECT_EQ(p2->blend, blend_mode::screen);
  ASSERT_EQ(reopened.value().preserved_blocks.size(), 1U);
  EXPECT_EQ(reopened.value().preserved_blocks[0].tag, "annotations/note.txt");
}

TEST(ImageKraXcf, XcfRoundTripEditAndPreserveUnknownProperties) {
  image_document doc;
  doc.width = 4;
  doc.height = 4;
  doc.mode = color_mode::rgb;
  doc.depth = bit_depth::bits8;

  layer l1;
  l1.kind = layer_kind::raster;
  l1.name = "Lower";
  l1.width = 4;
  l1.height = 4;
  l1.channel_count = 4;
  l1.pixels.assign(std::size_t{4} * 4U * 4U, 0x22U);

  layer l2;
  l2.kind = layer_kind::raster;
  l2.name = "Upper";
  l2.opacity = 190;
  l2.blend = blend_mode::multiply;
  l2.width = 4;
  l2.height = 4;
  l2.channel_count = 4;
  l2.pixels.assign(std::size_t{4} * 4U * 4U, 0x88U);
  l2.preserved_blocks.push_back(
      preserved_block{"21", "xcf_layer_prop", {1, 2, 3, 4}});

  doc.layers.push_back(l1);
  doc.layers.push_back(l2);
  doc.add_preserved_block(preserved_block{"21", "xcf_prop", {5, 6, 7, 8}});

  auto enc = encode_xcf(doc);
  ASSERT_TRUE(enc.has_value()) << enc.error().to_string();
  auto opened = decode_xcf(enc.value());
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  EXPECT_EQ(opened.value().source_format, format_id::xcf);
  EXPECT_EQ(opened.value().layers.size(), 2U);

  auto edited = std::move(opened).take_value();
  auto* up = edited.find_layer_by_name("Upper");
  ASSERT_NE(up, nullptr);
  up->visible = false;
  auto enc2 = encode_xcf(edited);
  ASSERT_TRUE(enc2.has_value());
  auto reopened = decode_xcf(enc2.value());
  ASSERT_TRUE(reopened.has_value());
  const auto* up2 = reopened.value().find_layer_by_name("Upper");
  ASSERT_NE(up2, nullptr);
  EXPECT_FALSE(up2->visible);
  EXPECT_EQ(up2->blend, blend_mode::multiply);
  ASSERT_EQ(up2->preserved_blocks.size(), 1U);
  EXPECT_EQ(up2->preserved_blocks[0].bytes,
            (std::vector<std::uint8_t>{1, 2, 3, 4}));
  ASSERT_EQ(reopened.value().preserved_blocks.size(), 1U);
  EXPECT_EQ(reopened.value().preserved_blocks[0].bytes,
            (std::vector<std::uint8_t>{5, 6, 7, 8}));
}

TEST(ImageKraXcf, RealGimpXcfFixtureDecodesLayersAndProperties) {
  const std::filesystem::path p =
      std::filesystem::path(QASSIMZ_IMAGE_FIXTURES_DIR) / "gimp_layers_8bit.xcf";
  std::ifstream in(p, std::ios::binary);
  ASSERT_TRUE(in.is_open()) << p.string();
  const std::vector<std::uint8_t> bytes(std::istreambuf_iterator<char>(in), {});

  auto res = decode_xcf(bytes);
  ASSERT_TRUE(res.has_value()) << res.error().to_string();
  const auto& doc = res.value();
  EXPECT_EQ(doc.source_format, format_id::xcf);
  EXPECT_EQ(doc.width, 40U);
  EXPECT_EQ(doc.height, 30U);
  EXPECT_EQ(doc.mode, color_mode::rgb);
  EXPECT_EQ(doc.depth, bit_depth::bits8);
  ASSERT_EQ(doc.layers.size(), 4U);

  EXPECT_EQ(doc.layers[0].name, "Background");
  EXPECT_TRUE(doc.layers[0].visible);
  EXPECT_EQ(doc.layers[0].opacity, 255U);
  EXPECT_EQ(doc.layers[0].pixels.size(), std::size_t{40} * 30U * 3U);

  EXPECT_EQ(doc.layers[1].name, "Multiply 60%");
  EXPECT_TRUE(doc.layers[1].visible);
  EXPECT_EQ(doc.layers[1].opacity, 153U);
  EXPECT_EQ(doc.layers[1].blend, blend_mode::multiply);
  EXPECT_EQ(doc.layers[1].x, 5);
  EXPECT_EQ(doc.layers[1].y, 4);

  EXPECT_EQ(doc.layers[2].name, "Screen off-canvas");
  EXPECT_TRUE(doc.layers[2].visible);
  EXPECT_EQ(doc.layers[2].blend, blend_mode::screen);
  EXPECT_EQ(doc.layers[2].x, -8);
  EXPECT_EQ(doc.layers[2].y, 20);

  EXPECT_EQ(doc.layers[3].name, "Hidden");
  EXPECT_FALSE(doc.layers[3].visible);
}


// ORDER 66 (image audit finding 2): every number in maindoc.xml goes through
// the shared strict parser, so a value that std::stoul would have thrown on,
// truncated, or read through the C locale is refused as a format error.
TEST(ImageKraXcf, RejectsMalformedNumericAttributes) {
  const char* const kBadNumbers[] = {"12abc", "0x10", "1e999", "-1",
                                     "99999999999999999999"};
  for (const char* bad : kBadNumbers) {
    SCOPED_TRACE(bad);
    const std::string xml = std::string("<?xml version=\"1.0\"?><DOC><IMAGE width=\"") +
                            bad + "\" height=\"4\" name=\"doc\"/></DOC>";
    const auto archive = qcore::image::test::build_stored_zip(
        {{"mimetype", "application/x-krita"}, {"maindoc.xml", xml}});
    const auto decoded = decode_kra(archive);
    ASSERT_FALSE(decoded.has_value()) << "accepted width=\"" << bad << "\"";
    EXPECT_EQ(decoded.error().code, qcore::image::errors::kBadFormat)
        << decoded.error().message;
  }

  const std::string bad_opacity =
      "<?xml version=\"1.0\"?><DOC><IMAGE width=\"4\" height=\"4\"/>"
      "<layer name=\"a\" opacity=\"half\" x=\"1\"/></DOC>";
  const auto archive = qcore::image::test::build_stored_zip(
      {{"mimetype", "application/x-krita"}, {"maindoc.xml", bad_opacity}});
  const auto decoded = decode_kra(archive);
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code, qcore::image::errors::kBadFormat)
      << decoded.error().message;

  const std::string bad_offset =
      "<?xml version=\"1.0\"?><DOC><IMAGE width=\"4\" height=\"4\"/>"
      "<layer name=\"a\" x=\"1e999\" y=\"0\"/></DOC>";
  const auto offset_archive = qcore::image::test::build_stored_zip(
      {{"mimetype", "application/x-krita"}, {"maindoc.xml", bad_offset}});
  const auto offset_decoded = decode_kra(offset_archive);
  ASSERT_FALSE(offset_decoded.has_value());
  EXPECT_EQ(offset_decoded.error().code, qcore::image::errors::kBadFormat)
      << offset_decoded.error().message;
}
}  // namespace
