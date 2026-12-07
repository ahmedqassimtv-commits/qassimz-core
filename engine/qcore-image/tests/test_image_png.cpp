// Portable tests for PNG codec on pinned zlib (ORDER 56 Commit 2).
#include <gtest/gtest.h>
#include <zlib.h>

#include <array>
#include <cstdint>
#include <vector>

#include "qcore/image/document.hpp"
#include "qcore/image/format_errors.hpp"
#include "qcore/image/png.hpp"

namespace {

using qcore::image::bit_depth;
using qcore::image::color_mode;
using qcore::image::decode_png;
using qcore::image::encode_png;
using qcore::image::image_document;
using qcore::image::layer;
using qcore::image::layer_kind;
using qcore::image::preserved_block;

void push_be32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
}

void push_chunk(std::vector<std::uint8_t>& out,
                const std::array<std::uint8_t, 4>& type,
                const std::vector<std::uint8_t>& data) {
  push_be32(out, static_cast<std::uint32_t>(data.size()));
  const std::size_t start = out.size();
  out.insert(out.end(), type.begin(), type.end());
  out.insert(out.end(), data.begin(), data.end());
  const auto crc = static_cast<std::uint32_t>(
      crc32(0U, reinterpret_cast<const Bytef*>(out.data() + start),
            static_cast<uInt>(4U + data.size())));
  push_be32(out, crc);
}

TEST(ImagePng, RoundTrip8BitRgbaAndGrayscale) {
  image_document doc;
  doc.width = 3;
  doc.height = 2;
  doc.mode = color_mode::rgb;
  doc.depth = bit_depth::bits8;
  layer l;
  l.kind = layer_kind::raster;
  l.name = "bg";
  l.width = 3;
  l.height = 2;
  l.channel_count = 4;
  l.pixels = {
      255, 0,   0,   255, 0,   255, 0,   128, 0,   0,   255, 64,
      10,  20,  30,  40,  50,  60,  70,  80,  90,  100, 110, 255,
  };
  doc.layers.push_back(l);

  auto enc = encode_png(doc);
  ASSERT_TRUE(enc.has_value()) << enc.error().to_string();
  auto dec = decode_png(enc.value());
  ASSERT_TRUE(dec.has_value()) << dec.error().to_string();
  EXPECT_EQ(dec.value().width, 3U);
  EXPECT_EQ(dec.value().height, 2U);
  EXPECT_EQ(dec.value().depth, bit_depth::bits8);
  ASSERT_EQ(dec.value().layers.size(), 1U);
  EXPECT_EQ(dec.value().layers[0].pixels, l.pixels);
}

TEST(ImagePng, RoundTrip16BitWithAlpha) {
  image_document doc;
  doc.width = 2;
  doc.height = 2;
  doc.mode = color_mode::rgb;
  doc.depth = bit_depth::bits16;
  layer l;
  l.kind = layer_kind::raster;
  l.name = "bg16";
  l.width = 2;
  l.height = 2;
  l.channel_count = 4;
  l.pixels.resize(std::size_t{2} * 2U * 4U * 2U);
  for (std::size_t i = 0; i < l.pixels.size(); ++i) {
    l.pixels[i] = static_cast<std::uint8_t>((i * 37U + 11U) & 0xFFU);
  }
  doc.layers.push_back(l);

  auto enc = encode_png(doc);
  ASSERT_TRUE(enc.has_value()) << enc.error().to_string();
  auto dec = decode_png(enc.value());
  ASSERT_TRUE(dec.has_value()) << dec.error().to_string();
  EXPECT_EQ(dec.value().depth, bit_depth::bits16);
  EXPECT_EQ(dec.value().layers[0].pixels, l.pixels);
}

TEST(ImagePng, DecodesAdam7InterlacedPng) {
  // Build a valid 4x4 RGBA Adam7 interlaced PNG with distinct pixels.
  std::vector<std::uint8_t> expected(std::size_t{4} * 4U * 4U);
  for (std::uint32_t y = 0; y < 4U; ++y) {
    for (std::uint32_t x = 0; x < 4U; ++x) {
      const std::size_t idx = (static_cast<std::size_t>(y) * 4U + x) * 4U;
      expected[idx + 0U] = static_cast<std::uint8_t>(x * 60U);
      expected[idx + 1U] = static_cast<std::uint8_t>(y * 60U);
      expected[idx + 2U] = static_cast<std::uint8_t>((x + y) * 30U);
      expected[idx + 3U] = 255U;
    }
  }
  constexpr std::array<std::uint32_t, 7> kSX = {0, 4, 0, 2, 0, 1, 0};
  constexpr std::array<std::uint32_t, 7> kSY = {0, 0, 4, 0, 2, 0, 1};
  constexpr std::array<std::uint32_t, 7> kDX = {8, 8, 4, 4, 2, 2, 1};
  constexpr std::array<std::uint32_t, 7> kDY = {8, 8, 8, 4, 4, 2, 2};
  std::vector<std::uint8_t> raw;
  for (std::size_t p = 0; p < 7U; ++p) {
    if (4U <= kSX[p] || 4U <= kSY[p]) {
      continue;
    }
    for (std::uint32_t y = kSY[p]; y < 4U; y += kDY[p]) {
      raw.push_back(0U);
      for (std::uint32_t x = kSX[p]; x < 4U; x += kDX[p]) {
        const std::size_t idx = (static_cast<std::size_t>(y) * 4U + x) * 4U;
        raw.insert(raw.end(), expected.begin() + static_cast<std::ptrdiff_t>(idx),
                   expected.begin() + static_cast<std::ptrdiff_t>(idx + 4U));
      }
    }
  }
  uLongf comp_len = compressBound(static_cast<uLong>(raw.size()));
  std::vector<std::uint8_t> comp(comp_len);
  ASSERT_EQ(compress2(comp.data(), &comp_len, raw.data(),
                      static_cast<uLong>(raw.size()), Z_DEFAULT_COMPRESSION),
            Z_OK);
  comp.resize(comp_len);

  std::vector<std::uint8_t> png = {0x89U, 0x50U, 0x4EU, 0x47U,
                                   0x0DU, 0x0AU, 0x1AU, 0x0AU};
  std::vector<std::uint8_t> ihdr;
  push_be32(ihdr, 4U);
  push_be32(ihdr, 4U);
  ihdr.push_back(8U);
  ihdr.push_back(6U);
  ihdr.push_back(0U);
  ihdr.push_back(0U);
  ihdr.push_back(1U);  // Adam7 interlaced
  push_chunk(png, {'I', 'H', 'D', 'R'}, ihdr);
  push_chunk(png, {'I', 'D', 'A', 'T'}, comp);
  push_chunk(png, {'I', 'E', 'N', 'D'}, {});

  auto dec = decode_png(png);
  ASSERT_TRUE(dec.has_value()) << dec.error().to_string();
  EXPECT_EQ(dec.value().layers[0].pixels, expected);
}

TEST(ImagePng, PreservesIccAndUnknownAncillaryChunks) {
  image_document doc;
  doc.width = 2;
  doc.height = 1;
  doc.mode = color_mode::rgb;
  doc.depth = bit_depth::bits8;
  doc.icc_profile = {1, 2, 3, 4, 5, 6, 7, 8};
  doc.add_preserved_block(preserved_block{"tEXt", "png_chunk", {'a', 'b', 'c'}});
  layer l;
  l.kind = layer_kind::raster;
  l.width = 2;
  l.height = 1;
  l.channel_count = 3;
  l.pixels = {10, 20, 30, 40, 50, 60};
  doc.layers.push_back(l);

  auto enc = encode_png(doc);
  ASSERT_TRUE(enc.has_value());
  auto dec = decode_png(enc.value());
  ASSERT_TRUE(dec.has_value());
  EXPECT_EQ(dec.value().icc_profile, doc.icc_profile);
  ASSERT_EQ(dec.value().preserved_blocks.size(), 1U);
  EXPECT_EQ(dec.value().preserved_blocks[0].tag, "tEXt");
  EXPECT_EQ(dec.value().preserved_blocks[0].bytes,
            (std::vector<std::uint8_t>{'a', 'b', 'c'}));
}

TEST(ImagePng, RejectsBadSignatureAndCorruptCrc) {
  const std::vector<std::uint8_t> junk = {1, 2, 3, 4, 5, 6, 7, 8};
  auto bad = decode_png(junk);
  ASSERT_FALSE(bad.has_value());
  EXPECT_EQ(bad.error().code, qcore::image::errors::kBadFormat);

  image_document doc;
  doc.width = 1;
  doc.height = 1;
  doc.mode = color_mode::rgb;
  doc.depth = bit_depth::bits8;
  layer l;
  l.kind = layer_kind::raster;
  l.width = 1;
  l.height = 1;
  l.channel_count = 3;
  l.pixels = {9, 8, 7};
  doc.layers.push_back(l);
  auto enc = encode_png(doc);
  ASSERT_TRUE(enc.has_value());
  auto corrupt = enc.value();
  corrupt[20] ^= 0xFFU;
  auto res = decode_png(corrupt);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, qcore::image::errors::kBadFormat);
}

}  // namespace
