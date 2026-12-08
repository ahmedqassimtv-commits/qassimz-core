// Portable tests for OpenRaster (.ora) & Paint.NET (.pdn) codecs (ORDER 56 Commit 6).
#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "qcore/image/document.hpp"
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

}  // namespace
