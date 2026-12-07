// Portable tests for PSD & PSB layered read/write, Phases A-C (ORDER 56 Commit 4).
#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "qcore/image/document.hpp"
#include "qcore/image/format_errors.hpp"
#include "qcore/image/psd.hpp"

namespace {

using qcore::image::adjustment_layer_data;
using qcore::image::bit_depth;
using qcore::image::blend_mode;
using qcore::image::color_mode;
using qcore::image::decode_psd;
using qcore::image::encode_psd;
using qcore::image::format_id;
using qcore::image::image_document;
using qcore::image::layer;
using qcore::image::layer_effect;
using qcore::image::layer_kind;
using qcore::image::layer_mask;
using qcore::image::preserved_block;
using qcore::image::psd_encode_options;
using qcore::image::text_layer_data;

image_document make_layered_psd_doc(color_mode mode, bit_depth depth) {
  image_document doc;
  doc.width = 4;
  doc.height = 4;
  doc.mode = mode;
  doc.depth = depth;

  const std::uint32_t ch = qcore::image::channel_count_for(mode, true);
  const std::size_t sb = qcore::image::bytes_per_sample(depth);

  layer bg;
  bg.kind = layer_kind::raster;
  bg.name = "Base";
  bg.visible = true;
  bg.opacity = 200;
  bg.blend = blend_mode::normal;
  bg.width = 4;
  bg.height = 4;
  bg.channel_count = ch;
  bg.pixels.assign(std::size_t{4} * 4U * ch * sb, 0x55U);
  bg.mask = layer_mask{0, 0, 4, 4, 255, true, false,
                       std::vector<std::uint8_t>(16U * sb, 0xCCU)};
  bg.effects.push_back(layer_effect{"lfx2", true, {1, 2, 3, 4}});
  bg.preserved_blocks.push_back(
      preserved_block{"SoLd", "psd_layer_block", {0xDE, 0xAD, 0xBE, 0xEF}});

  layer grp;
  grp.kind = layer_kind::group;
  grp.name = "Art";
  grp.blend = blend_mode::pass_through;

  layer txt;
  txt.kind = layer_kind::text;
  txt.name = "Headline";
  txt.text = text_layer_data{"QASSIMZ", "Inter", 18.0F, {255, 255, 255, 255}, {}};

  layer adj;
  adj.kind = layer_kind::adjustment;
  adj.name = "Curves";
  adj.adjustment = adjustment_layer_data{"curv", {10, 20, 30, 40}};

  grp.children.push_back(txt);
  grp.children.push_back(adj);

  doc.layers.push_back(bg);
  doc.layers.push_back(grp);
  doc.icc_profile = {0x00, 0x01, 0x02, 0x03};
  doc.add_preserved_block(
      preserved_block{"1045", "psd_resource", {7, 8, 9, 10}});
  doc.add_preserved_block(
      preserved_block{"Patt", "psd_global_block", {0xAA, 0xBB, 0xCC, 0xDD}});
  return doc;
}

TEST(ImagePsd, RoundTripPhasesAToCEditAndPreserveUnrepresentedBlocks) {
  auto doc = make_layered_psd_doc(color_mode::rgb, bit_depth::bits8);
  auto enc = encode_psd(doc, psd_encode_options{false});
  ASSERT_TRUE(enc.has_value()) << enc.error().to_string();

  auto opened = decode_psd(enc.value());
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  EXPECT_EQ(opened.value().source_format, format_id::psd);
  EXPECT_EQ(opened.value().total_layer_count(), 4U);

  // Edit one layer property, save, reopen, and verify every layer + preserved
  // block stays intact (ORDER 56 §5).
  auto edited = std::move(opened).take_value();
  auto* base = edited.find_layer_by_name("Base");
  ASSERT_NE(base, nullptr);
  base->opacity = 123;
  base->blend = blend_mode::multiply;
  base->visible = false;

  auto enc2 = encode_psd(edited, psd_encode_options{false});
  ASSERT_TRUE(enc2.has_value());
  auto reopened = decode_psd(enc2.value());
  ASSERT_TRUE(reopened.has_value());

  const auto* base2 = reopened.value().find_layer_by_name("Base");
  ASSERT_NE(base2, nullptr);
  EXPECT_EQ(base2->opacity, 123U);
  EXPECT_EQ(base2->blend, blend_mode::multiply);
  EXPECT_FALSE(base2->visible);
  ASSERT_TRUE(base2->mask.has_value());
  if (base2->mask.has_value()) { EXPECT_EQ(base2->mask->pixels.size(), 16U); }
  ASSERT_EQ(base2->effects.size(), 1U);
  EXPECT_EQ(base2->effects[0].kind, "lfx2");
  ASSERT_EQ(base2->preserved_blocks.size(), 1U);
  EXPECT_EQ(base2->preserved_blocks[0].tag, "SoLd");
  EXPECT_EQ(base2->preserved_blocks[0].bytes,
            (std::vector<std::uint8_t>{0xDE, 0xAD, 0xBE, 0xEF}));

  const auto* txt2 = reopened.value().find_layer_by_name("Headline");
  ASSERT_NE(txt2, nullptr);
  EXPECT_EQ(txt2->kind, layer_kind::text);
  ASSERT_TRUE(txt2->text.has_value());
  if (txt2->text.has_value()) { EXPECT_EQ(txt2->text->text, "QASSIMZ"); }

  const auto* adj2 = reopened.value().find_layer_by_name("Curves");
  ASSERT_NE(adj2, nullptr);
  EXPECT_EQ(adj2->kind, layer_kind::adjustment);
  ASSERT_TRUE(adj2->adjustment.has_value());
  if (adj2->adjustment.has_value()) { EXPECT_EQ(adj2->adjustment->kind, "curv"); }
  EXPECT_EQ(reopened.value().icc_profile, doc.icc_profile);
  EXPECT_EQ(reopened.value().preserved_blocks.size(), 2U);
}

TEST(ImagePsd, SupportsPsb64BitAndAllColorModesAndBitDepths) {
  for (const auto mode :
       {color_mode::grayscale, color_mode::rgb, color_mode::cmyk, color_mode::lab}) {
    for (const auto depth :
         {bit_depth::bits8, bit_depth::bits16, bit_depth::bits32}) {
      auto doc = make_layered_psd_doc(mode, depth);
      auto enc = encode_psd(doc, psd_encode_options{true});
      ASSERT_TRUE(enc.has_value()) << enc.error().to_string();
      auto dec = decode_psd(enc.value());
      ASSERT_TRUE(dec.has_value()) << dec.error().to_string();
      EXPECT_EQ(dec.value().source_format, format_id::psb);
      EXPECT_EQ(dec.value().mode, mode);
      EXPECT_EQ(dec.value().depth, depth);
      EXPECT_EQ(dec.value().total_layer_count(), 4U);
    }
  }
}

TEST(ImagePsd, RejectsInvalidSignature) {
  const std::vector<std::uint8_t> bad = {'N', 'O', 'P', 'E'};
  auto res = decode_psd(bad);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, qcore::image::errors::kBadFormat);
}

}  // namespace
