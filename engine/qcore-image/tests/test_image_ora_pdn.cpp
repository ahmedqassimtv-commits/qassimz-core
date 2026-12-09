// Portable tests for OpenRaster (.ora) & Paint.NET (.pdn) codecs (ORDER 56 Commit 6).
#include <gtest/gtest.h>

#include <cstdint>
#include <locale>
#include <string>
#include <vector>

#include "image_test_util.hpp"
#include "qcore/image/decode.hpp"
#include "qcore/image/document.hpp"
#include "qcore/image/format_errors.hpp"
#include "qcore/image/ora_pdn.hpp"

namespace {

using qcore::image::bit_depth;
using qcore::image::blend_mode;
using qcore::image::color_mode;
using qcore::image::decode_ora;
using qcore::image::decode_pdn;
using qcore::image::encode_ora;
using qcore::image::encode_pdn;
using qcore::image::format_id;
using qcore::image::image_document;
using qcore::image::layer;
using qcore::image::layer_kind;
using qcore::image::preserved_block;

TEST(ImageOraPdn, OpenRasterRoundTripEditAndPreserveExtraEntry) {
  image_document doc;
  doc.width = 4;
  doc.height = 4;
  doc.mode = color_mode::rgb;
  doc.depth = bit_depth::bits8;

  layer bg;
  bg.kind = layer_kind::raster;
  bg.name = "Canvas";
  bg.width = 4;
  bg.height = 4;
  bg.channel_count = 4;
  bg.pixels.assign(std::size_t{4} * 4U * 4U, 0x70U);

  layer grp;
  grp.kind = layer_kind::group;
  grp.name = "Ink";
  layer fg;
  fg.kind = layer_kind::raster;
  fg.name = "Lines";
  fg.blend = blend_mode::multiply;
  fg.opacity = 180;
  fg.width = 4;
  fg.height = 4;
  fg.channel_count = 4;
  fg.pixels.assign(std::size_t{4} * 4U * 4U, 0x20U);
  grp.children.push_back(fg);

  doc.layers.push_back(bg);
  doc.layers.push_back(grp);
  doc.add_preserved_block(
      preserved_block{"meta/extra.bin", "ora_entry", {1, 3, 5, 7}});

  auto enc = encode_ora(doc);
  ASSERT_TRUE(enc.has_value()) << enc.error().to_string();
  auto opened = decode_ora(enc.value());
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  EXPECT_EQ(opened.value().source_format, format_id::ora);
  EXPECT_EQ(opened.value().total_layer_count(), 3U);

  auto edited = std::move(opened).take_value();
  auto* lines = edited.find_layer_by_name("Lines");
  ASSERT_NE(lines, nullptr);
  lines->visible = false;
  auto enc2 = encode_ora(edited);
  ASSERT_TRUE(enc2.has_value());
  auto reopened = decode_ora(enc2.value());
  ASSERT_TRUE(reopened.has_value());
  const auto* lines2 = reopened.value().find_layer_by_name("Lines");
  ASSERT_NE(lines2, nullptr);
  EXPECT_FALSE(lines2->visible);
  EXPECT_EQ(lines2->blend, blend_mode::multiply);
  ASSERT_EQ(reopened.value().preserved_blocks.size(), 1U);
  EXPECT_EQ(reopened.value().preserved_blocks[0].tag, "meta/extra.bin");
}

TEST(ImageOraPdn, PaintNetRoundTripEditAndPreserveMetadata) {
  image_document doc;
  doc.width = 3;
  doc.height = 3;
  doc.mode = color_mode::rgb;
  doc.depth = bit_depth::bits8;

  layer l1;
  l1.kind = layer_kind::raster;
  l1.name = "Base";
  l1.width = 3;
  l1.height = 3;
  l1.channel_count = 4;
  l1.pixels.assign(std::size_t{3} * 3U * 4U, 0x44U);

  layer l2;
  l2.kind = layer_kind::raster;
  l2.name = "Highlight";
  l2.opacity = 150;
  l2.blend = blend_mode::overlay;
  l2.width = 3;
  l2.height = 3;
  l2.channel_count = 4;
  l2.pixels.assign(std::size_t{3} * 3U * 4U, 0xEEU);

  doc.layers.push_back(l1);
  doc.layers.push_back(l2);
  doc.add_preserved_block(
      preserved_block{"pdn:userData", "pdn_meta", {0xCA, 0xFE, 0xBA, 0xBE}});

  auto enc = encode_pdn(doc);
  ASSERT_TRUE(enc.has_value()) << enc.error().to_string();
  auto opened = decode_pdn(enc.value());
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  EXPECT_EQ(opened.value().source_format, format_id::pdn);

  auto edited = std::move(opened).take_value();
  auto* hl = edited.find_layer_by_name("Highlight");
  ASSERT_NE(hl, nullptr);
  hl->opacity = 99;
  auto enc2 = encode_pdn(edited);
  ASSERT_TRUE(enc2.has_value());
  auto reopened = decode_pdn(enc2.value());
  ASSERT_TRUE(reopened.has_value());
  const auto* hl2 = reopened.value().find_layer_by_name("Highlight");
  ASSERT_NE(hl2, nullptr);
  EXPECT_EQ(hl2->opacity, 99U);
  EXPECT_EQ(hl2->blend, blend_mode::overlay);
  ASSERT_EQ(reopened.value().preserved_blocks.size(), 1U);
  EXPECT_EQ(reopened.value().preserved_blocks[0].bytes,
            (std::vector<std::uint8_t>{0xCA, 0xFE, 0xBA, 0xBE}));
}


// ORDER 66 (image audit finding 2): stack.xml numbers are parsed strictly and
// without the C locale.
TEST(ImageOraPdn, RejectsMalformedNumericAttributes) {
  const char* const kBadNumbers[] = {"12abc", "0x10", "1e999", "-1",
                                     "99999999999999999999"};
  for (const char* bad : kBadNumbers) {
    SCOPED_TRACE(bad);
    const std::string xml =
        std::string("<image w=\"") + bad +
        "\" h=\"4\"><stack name=\"root\">"
        "<layer name=\"l\" src=\"data/l.png\"/></stack></image>";
    const auto archive = qcore::image::test::build_stored_zip(
        {{"mimetype", "image/openraster"}, {"stack.xml", xml}});
    const auto decoded = decode_ora(archive);
    ASSERT_FALSE(decoded.has_value()) << "accepted w=\"" << bad << "\"";
    EXPECT_EQ(decoded.error().code, qcore::image::errors::kBadFormat)
        << decoded.error().message;
  }

  const std::string bad_opacity =
      "<image w=\"4\" h=\"4\"><stack name=\"root\">"
      "<layer name=\"l\" src=\"data/l.png\" opacity=\"half\"/>"
      "</stack></image>";
  const auto archive = qcore::image::test::build_stored_zip(
      {{"mimetype", "image/openraster"}, {"stack.xml", bad_opacity}});
  const auto decoded = decode_ora(archive);
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code, qcore::image::errors::kBadFormat)
      << decoded.error().message;
}

// A locale whose decimal separator is a comma. std::stod reads "0.5" as 0
// under it (the F-17 class); std::from_chars ignores the locale entirely.
struct comma_decimal : std::numpunct<char> {
  char do_decimal_point() const override { return ','; }
};

class scoped_comma_locale {
 public:
  scoped_comma_locale() : previous_(std::locale()) {
    std::locale::global(std::locale(previous_, new comma_decimal()));
  }
  ~scoped_comma_locale() {
    // Restoring the locale must not throw out of a destructor: the assertions
    // have already run, and an escaping exception would terminate the process.
    try {
      std::locale::global(previous_);
    } catch (...) {
    }
  }
  scoped_comma_locale(const scoped_comma_locale&) = delete;
  scoped_comma_locale& operator=(const scoped_comma_locale&) = delete;
  scoped_comma_locale(scoped_comma_locale&&) = delete;
  scoped_comma_locale& operator=(scoped_comma_locale&&) = delete;

 private:
  std::locale previous_;
};

TEST(ImageOraPdn, OpacityParsesUnderCommaDecimalLocale) {
  const std::string xml =
      "<image w=\"4\" h=\"4\"><stack name=\"root\">"
      "<stack name=\"inner\" opacity=\"0.5\"></stack></stack></image>";
  const auto archive = qcore::image::test::build_stored_zip(
      {{"mimetype", "image/openraster"}, {"stack.xml", xml}});
  scoped_comma_locale guard;
  const auto decoded = decode_ora(archive);
  ASSERT_TRUE(decoded.has_value()) << decoded.error().to_string();
  const auto* inner = decoded.value().find_layer_by_name("inner");
  ASSERT_NE(inner, nullptr);
  EXPECT_EQ(inner->opacity, 128);
}
}  // namespace
