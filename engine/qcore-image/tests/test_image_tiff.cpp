// Portable tests for baseline & Photoshop-layered TIFF codec (ORDER 56 Commit 5).
#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "qcore/image/document.hpp"
#include "qcore/image/tiff.hpp"

namespace {

using qcore::image::bit_depth;
using qcore::image::blend_mode;
using qcore::image::color_mode;
using qcore::image::decode_tiff;
using qcore::image::encode_tiff;
using qcore::image::format_id;
using qcore::image::image_document;
using qcore::image::layer;
using qcore::image::layer_kind;
using qcore::image::preserved_block;
using qcore::image::tiff_encode_options;

TEST(ImageTiff, RoundTripLayeredPhotoshopTiffAndEditLayer) {
  image_document doc;
  doc.width = 4;
  doc.height = 4;
  doc.mode = color_mode::rgb;
  doc.depth = bit_depth::bits8;

  layer a;
  a.kind = layer_kind::raster;
  a.name = "Bottom";
  a.width = 4;
  a.height = 4;
  a.channel_count = 4;
  a.pixels.assign(std::size_t{4} * 4U * 4U, 0x30U);

  layer b;
  b.kind = layer_kind::raster;
  b.name = "Top";
  b.opacity = 180;
  b.blend = blend_mode::screen;
  b.width = 4;
  b.height = 4;
  b.channel_count = 4;
  b.pixels.assign(std::size_t{4} * 4U * 4U, 0xA0U);
  b.preserved_blocks.push_back(
      preserved_block{"SoLd", "psd_layer_block", {1, 2, 3, 4}});

  doc.layers.push_back(a);
  doc.layers.push_back(b);
  doc.icc_profile = {0x11, 0x22, 0x33, 0x44};
  doc.add_preserved_block(preserved_block{"65000", "tiff_tag", {9, 8, 7, 6, 5}});

  auto enc = encode_tiff(doc);
  ASSERT_TRUE(enc.has_value()) << enc.error().to_string();
  auto opened = decode_tiff(enc.value());
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  EXPECT_EQ(opened.value().source_format, format_id::tiff);
  EXPECT_EQ(opened.value().layers.size(), 2U);

  auto edited = std::move(opened).take_value();
  auto* top = edited.find_layer_by_name("Top");
  ASSERT_NE(top, nullptr);
  top->opacity = 77;
  auto enc2 = encode_tiff(edited);
  ASSERT_TRUE(enc2.has_value());
  auto reopened = decode_tiff(enc2.value());
  ASSERT_TRUE(reopened.has_value());
  const auto* top2 = reopened.value().find_layer_by_name("Top");
  ASSERT_NE(top2, nullptr);
  EXPECT_EQ(top2->opacity, 77U);
  EXPECT_EQ(top2->blend, blend_mode::screen);
  ASSERT_EQ(top2->preserved_blocks.size(), 1U);
  EXPECT_EQ(top2->preserved_blocks[0].bytes,
            (std::vector<std::uint8_t>{1, 2, 3, 4}));
  EXPECT_EQ(reopened.value().icc_profile, doc.icc_profile);
  ASSERT_EQ(reopened.value().preserved_blocks.size(), 1U);
  EXPECT_EQ(reopened.value().preserved_blocks[0].tag, "65000");
}

TEST(ImageTiff, RoundTripBaselineStrippedAndTiledWithDeflate) {
  image_document doc;
  doc.width = 6;
  doc.height = 5;
  doc.mode = color_mode::rgb;
  doc.depth = bit_depth::bits8;
  layer bg;
  bg.kind = layer_kind::raster;
  bg.name = "Background";
  bg.width = 6;
  bg.height = 5;
  bg.channel_count = 3;
  bg.pixels.resize(std::size_t{6} * 5U * 3U);
  for (std::size_t i = 0; i < bg.pixels.size(); ++i) {
    bg.pixels[i] = static_cast<std::uint8_t>((i * 19U) & 0xFFU);
  }
  doc.layers.push_back(bg);

  for (const tiff_encode_options opts : {
           tiff_encode_options{false, 16, false},
           tiff_encode_options{true, 4, true},
       }) {
    auto enc = encode_tiff(doc, opts);
    ASSERT_TRUE(enc.has_value()) << enc.error().to_string();
    auto dec = decode_tiff(enc.value());
    ASSERT_TRUE(dec.has_value()) << dec.error().to_string();
    ASSERT_EQ(dec.value().layers.size(), 1U);
    EXPECT_EQ(dec.value().layers[0].pixels, bg.pixels);
  }
}

TEST(ImageTiff, RejectsWrappedIfdOffsetWithoutReading) {
  // IFD offset 0xFFFFFFFF: adding two to it in 32-bit arithmetic wraps to one,
  // which a size guard can accept, and the entry-count read that follows then
  // lands out of bounds. The decoder must refuse the file as a format error.
  const std::vector<std::uint8_t> bytes{0x49, 0x49, 0x2A, 0x00, 0xFF,
                                       0xFF, 0xFF, 0xFF};
  const auto opened = decode_tiff(bytes);
  ASSERT_FALSE(opened.has_value());
  EXPECT_NE(opened.error().to_string().find("IFD offset out of range"),
            std::string::npos);
}

}  // namespace

