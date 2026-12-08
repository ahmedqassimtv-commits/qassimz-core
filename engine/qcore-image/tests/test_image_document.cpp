// Portable tests for qcore::image::image_document (ORDER 56 Commit 1).
#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "qcore/image/document.hpp"
#include "qcore/image/format_errors.hpp"

namespace {

using qcore::image::adjustment_layer_data;
using qcore::image::bit_depth;
using qcore::image::blend_mode;
using qcore::image::color_mode;
using qcore::image::image_document;
using qcore::image::layer;
using qcore::image::layer_effect;
using qcore::image::layer_kind;
using qcore::image::layer_mask;
using qcore::image::preserved_block;
using qcore::image::text_layer_data;

TEST(ImageDocument, HoldsAllLayerKindsAndPreservationSlots) {
  image_document doc;
  doc.width = 4;
  doc.height = 4;
  doc.mode = color_mode::rgb;
  doc.depth = bit_depth::bits8;

  layer bg;
  bg.id = 1;
  bg.kind = layer_kind::raster;
  bg.name = "Background";
  bg.width = 4;
  bg.height = 4;
  bg.channel_count = 4;
  bg.pixels.assign(std::size_t{4} * 4U * 4U, 0x80U);
  bg.mask = layer_mask{0, 0, 4, 4, 255, true, false,
                       std::vector<std::uint8_t>(16U, 0xFFU)};
  bg.effects.push_back(layer_effect{"dsdw", true, {1, 2, 3}});

  layer grp;
  grp.id = 2;
  grp.kind = layer_kind::group;
  grp.name = "Header";
  grp.blend = blend_mode::pass_through;

  layer txt;
  txt.id = 3;
  txt.kind = layer_kind::text;
  txt.name = "Title";
  txt.text = text_layer_data{"Hello", "Sans", 24.0F, {255, 255, 255, 255},
                             {0xAA, 0xBB}};

  layer adj;
  adj.id = 4;
  adj.kind = layer_kind::adjustment;
  adj.name = "Levels";
  adj.adjustment = adjustment_layer_data{"levl", {0x10, 0x20, 0x30}};

  grp.children.push_back(txt);
  grp.children.push_back(adj);
  doc.layers.push_back(bg);
  doc.layers.push_back(grp);
  doc.add_preserved_block(preserved_block{"SoLd", "document", {9, 8, 7, 6}});

  EXPECT_TRUE(qcore::image::validate_document(doc).has_value());
  EXPECT_EQ(doc.total_layer_count(), 4U);
  const auto* title = doc.find_layer_by_name("Title");
  ASSERT_NE(title, nullptr);
  ASSERT_TRUE(title->text.has_value());
  if (title->text.has_value()) {
    EXPECT_EQ(title->text->text, "Hello");
  }
  ASSERT_EQ(doc.preserved_blocks.size(), 1U);
  EXPECT_EQ(doc.preserved_blocks[0].tag, "SoLd");
  EXPECT_EQ(doc.preserved_blocks[0].bytes, (std::vector<std::uint8_t>{9, 8, 7, 6}));
}

TEST(ImageDocument, RejectsMismatchedPixelBufferAndMarksReadOnly) {
  image_document doc;
  doc.width = 2;
  doc.height = 2;
  doc.depth = bit_depth::bits16;

  layer bad;
  bad.kind = layer_kind::raster;
  bad.name = "Broken";
  bad.width = 2;
  bad.height = 2;
  bad.channel_count = 4;
  bad.pixels = {1, 2, 3};  // expected 2*2*4*2 = 32 bytes
  doc.layers.push_back(bad);

  auto res = qcore::image::validate_document(doc);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, qcore::image::errors::kInvalidDocument);

  doc.mark_read_only("unsupported smart object");
  EXPECT_TRUE(doc.read_only);
  EXPECT_EQ(doc.read_only_warning, "unsupported smart object");
  EXPECT_EQ(qcore::image::channel_count_for(color_mode::cmyk, true), 5U);
  EXPECT_EQ(qcore::image::bytes_per_sample(bit_depth::bits32), 4U);
}

}  // namespace
