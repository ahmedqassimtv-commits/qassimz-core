// Portable tests for from-scratch JPEG codec (ORDER 56 Commit 3).
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <vector>

#include "qcore/image/document.hpp"
#include "qcore/image/format_errors.hpp"
#include "qcore/image/jpeg.hpp"

namespace {

using qcore::image::bit_depth;
using qcore::image::color_mode;
using qcore::image::decode_jpeg;
using qcore::image::encode_jpeg;
using qcore::image::image_document;
using qcore::image::jpeg_encode_options;
using qcore::image::layer;
using qcore::image::layer_kind;

image_document make_gradient_rgb(std::uint32_t w, std::uint32_t h) {
  image_document doc;
  doc.width = w;
  doc.height = h;
  doc.mode = color_mode::rgb;
  doc.depth = bit_depth::bits8;
  layer l;
  l.kind = layer_kind::raster;
  l.width = w;
  l.height = h;
  l.channel_count = 3;
  l.pixels.resize(static_cast<std::size_t>(w) * h * 3U);
  for (std::uint32_t y = 0; y < h; ++y) {
    for (std::uint32_t x = 0; x < w; ++x) {
      const std::size_t i = (static_cast<std::size_t>(y) * w + x) * 3U;
      l.pixels[i + 0U] = static_cast<std::uint8_t>((x * 255U) / (w > 1 ? w - 1 : 1));
      l.pixels[i + 1U] = static_cast<std::uint8_t>((y * 255U) / (h > 1 ? h - 1 : 1));
      l.pixels[i + 2U] = 128U;
    }
  }
  doc.layers.push_back(std::move(l));
  return doc;
}

TEST(ImageJpeg, Baseline444And420AndRestartMarkersDecodeWithinTolerance) {
  const auto src = make_gradient_rgb(16, 16);
  for (const jpeg_encode_options opts : {
           jpeg_encode_options{95, false, 0},
           jpeg_encode_options{95, true, 0},
           jpeg_encode_options{95, false, 2},
       }) {
    auto enc = encode_jpeg(src, opts);
    ASSERT_TRUE(enc.has_value()) << enc.error().to_string();
    auto dec = decode_jpeg(enc.value());
    ASSERT_TRUE(dec.has_value()) << dec.error().to_string();
    ASSERT_EQ(dec.value().width, 16U);
    ASSERT_EQ(dec.value().height, 16U);
    const auto& got = dec.value().layers[0].pixels;
    const auto& exp = src.layers[0].pixels;
    ASSERT_EQ(got.size(), exp.size());
    int max_diff = 0;
    for (std::size_t i = 0; i < got.size(); ++i) {
      const int d = std::abs(static_cast<int>(got[i]) - static_cast<int>(exp[i]));
      if (d > max_diff) {
        max_diff = d;
      }
    }
    EXPECT_LE(max_diff, opts.subsample_420 ? 16 : 6);
  }
}

TEST(ImageJpeg, DecodesProgressiveGrayscaleFixture) {
  // Minimal valid 8x8 progressive (SOF2) grayscale JPEG: DC scan (ss=0,se=0)
  // + AC scan (ss=1,se=63), flat mid-gray (128).
  const std::vector<std::uint8_t> prog_jpeg = {
      0xFF, 0xD8,  // SOI
      0xFF, 0xDB, 0x00, 0x43, 0x00,  // DQT 0 (all 1s)
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
      1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
      0xFF, 0xC2, 0x00, 0x0B, 0x08, 0x00, 0x08, 0x00, 0x08, 0x01, 0x01, 0x11, 0x00,  // SOF2 8x8 gray
      0xFF, 0xC4, 0x00, 0x14, 0x00,  // DHT DC 0: 1 symbol (0x00 -> bit '0')
      1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x00,
      0xFF, 0xC4, 0x00, 0x14, 0x10,  // DHT AC 0: 1 symbol (0x00 EOB -> bit '0')
      1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x00,
      0xFF, 0xDA, 0x00, 0x08, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00,  // SOS DC scan
      0x7F,  // bit '0' (DC diff = 0) + 1-pad
      0xFF, 0xDA, 0x00, 0x08, 0x01, 0x01, 0x00, 0x01, 0x3F, 0x00,  // SOS AC scan
      0x7F,  // bit '0' (EOB) + 1-pad
      0xFF, 0xD9  // EOI
  };
  auto dec = decode_jpeg(prog_jpeg);
  ASSERT_TRUE(dec.has_value()) << dec.error().to_string();
  EXPECT_EQ(dec.value().width, 8U);
  EXPECT_EQ(dec.value().height, 8U);
  EXPECT_EQ(dec.value().mode, color_mode::grayscale);
  ASSERT_EQ(dec.value().layers[0].pixels.size(), 64U);
  for (const std::uint8_t px : dec.value().layers[0].pixels) {
    EXPECT_EQ(px, 128U);
  }
}

TEST(ImageJpeg, UnmodifiedSavePassThroughReturnsOriginalBytes) {
  auto src = make_gradient_rgb(8, 8);
  src.exif_data = {'E', 'x', 'i', 'f', 0, 0, 'M', 'M', 0, 42, 0, 0, 0, 8};
  src.icc_profile = {0x00, 0x00, 0x00, 0x10, 'a', 'c', 's', 'p', 1, 2, 3, 4};

  auto enc = encode_jpeg(src, jpeg_encode_options{92, false, 0});
  ASSERT_TRUE(enc.has_value());
  auto opened = decode_jpeg(enc.value());
  ASSERT_TRUE(opened.has_value());
  EXPECT_EQ(opened.value().exif_data, src.exif_data);
  EXPECT_EQ(opened.value().icc_profile, src.icc_profile);

  // Unmodified save is an explicit pass-through returning doc.original_bytes.
  auto resaved = encode_jpeg(opened.value());
  ASSERT_TRUE(resaved.has_value());
  EXPECT_EQ(resaved.value(), enc.value());
}

TEST(ImageJpeg, EditedSaveReencodesAndPreservesExifAndIcc) {
  auto src = make_gradient_rgb(8, 8);
  src.exif_data = {'E', 'x', 'i', 'f', 0, 0, 'M', 'M', 0, 42, 0, 0, 0, 8};
  src.icc_profile = {0x00, 0x00, 0x00, 0x10, 'a', 'c', 's', 'p', 1, 2, 3, 4};

  auto enc = encode_jpeg(src, jpeg_encode_options{92, false, 0});
  ASSERT_TRUE(enc.has_value());
  auto opened = decode_jpeg(enc.value());
  ASSERT_TRUE(opened.has_value());

  // Edited save re-encodes pixels through the DCT/Huffman encoder and keeps Exif/ICC.
  auto edited = std::move(opened).take_value();
  std::fill(edited.layers[0].pixels.begin(), edited.layers[0].pixels.end(), 220U);
  edited.modified = true;
  auto edited_enc = encode_jpeg(edited, jpeg_encode_options{95, false, 0});
  ASSERT_TRUE(edited_enc.has_value());
  EXPECT_NE(edited_enc.value(), enc.value());
  auto reopened = decode_jpeg(edited_enc.value());
  ASSERT_TRUE(reopened.has_value());
  EXPECT_EQ(reopened.value().exif_data, src.exif_data);
  EXPECT_EQ(reopened.value().icc_profile, src.icc_profile);
  EXPECT_NEAR(reopened.value().layers[0].pixels[0], 220, 4);
}

TEST(ImageJpeg, RejectsInvalidSignature) {
  const std::vector<std::uint8_t> not_jpeg = {0x89, 0x50, 0x4E, 0x47};
  auto res = decode_jpeg(not_jpeg);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, qcore::image::errors::kBadFormat);
}

}  // namespace
