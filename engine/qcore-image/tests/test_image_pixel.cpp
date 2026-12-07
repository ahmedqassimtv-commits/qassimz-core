// qcore-image pixel format and conversion tests (ORDER 55 rule 37a).
// Expected values are hand-computed from the fixed conversion
// semantics in pixel.hpp; the test reads buffer bytes directly rather
// than through production helpers, so the vectors stay independent.
#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

#include "qcore/image/errors.hpp"
#include "qcore/image/pixel.hpp"

namespace {

using qcore::image::channel_kind;
using qcore::image::convert;
using qcore::image::convert_options;
using qcore::image::image_dimensions;
using qcore::image::pixel_buffer;
using qcore::image::pixel_format;

std::vector<std::byte> to_bytes(const std::vector<std::uint8_t>& raw) {
  std::vector<std::byte> bytes(raw.size());
  std::memcpy(bytes.data(), raw.data(), raw.size());
  return bytes;
}

pixel_buffer make_buffer(pixel_format format, image_dimensions dimensions,
                         const std::vector<std::uint8_t>& raw) {
  auto buffer =
      pixel_buffer::from_bytes(format, dimensions, to_bytes(raw));
  if (!buffer.has_value()) {
    ADD_FAILURE() << "make_buffer: " << buffer.error().to_string();
    auto fallback = pixel_buffer::create(format, image_dimensions{1, 1});
    return std::move(fallback).take_value();
  }
  return std::move(buffer).take_value();
}

std::uint32_t byte_at(const pixel_buffer& buffer, std::size_t offset) {
  return std::to_integer<std::uint32_t>(buffer.bytes()[offset]);
}

std::uint32_t u16_at(const pixel_buffer& buffer, std::size_t offset) {
  return byte_at(buffer, offset) | (byte_at(buffer, offset + 1) << 8U);
}

float f32_at(const pixel_buffer& buffer, std::size_t offset) {
  const std::uint32_t bits = byte_at(buffer, offset) |
                             (byte_at(buffer, offset + 1) << 8U) |
                             (byte_at(buffer, offset + 2) << 16U) |
                             (byte_at(buffer, offset + 3) << 24U);
  return std::bit_cast<float>(bits);
}

struct float_write {
  std::size_t offset = 0;
  float value = 0.0F;
};

void write_float_at(std::vector<std::uint8_t>& raw, float_write write) {
  const std::uint32_t bits = std::bit_cast<std::uint32_t>(write.value);
  raw[write.offset] = static_cast<std::uint8_t>(bits & 0xFFU);
  raw[write.offset + 1] = static_cast<std::uint8_t>((bits >> 8U) & 0xFFU);
  raw[write.offset + 2] = static_cast<std::uint8_t>((bits >> 16U) & 0xFFU);
  raw[write.offset + 3] = static_cast<std::uint8_t>((bits >> 24U) & 0xFFU);
}

std::vector<std::uint8_t> u16_bytes(
    const std::vector<std::uint32_t>& values) {
  std::vector<std::uint8_t> raw;
  for (const std::uint32_t value : values) {
    raw.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    raw.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
  }
  return raw;
}

TEST(ImagePixel, FormatFacts) {
  struct facts {
    pixel_format format;
    std::uint32_t channels;
    std::uint32_t bytes_per_pixel;
    channel_kind kind;
    bool premultiplied;
    bool alpha;
  };
  const std::array<facts, 7> table = {{
      {pixel_format::rgba8_unorm_premul, 4, 4, channel_kind::unorm8, true,
       true},
      {pixel_format::rgba8_unorm_straight, 4, 4, channel_kind::unorm8,
       false, true},
      {pixel_format::rgba16_unorm_premul, 4, 8, channel_kind::unorm16,
       true, true},
      {pixel_format::rgba16_unorm_straight, 4, 8, channel_kind::unorm16,
       false, true},
      {pixel_format::rgba32_float_premul, 4, 16, channel_kind::float32,
       true, true},
      {pixel_format::gray8_unorm, 1, 1, channel_kind::unorm8, false,
       false},
      {pixel_format::gray16_unorm, 1, 2, channel_kind::unorm16, false,
       false},
  }};
  for (const facts& row : table) {
    EXPECT_EQ(qcore::image::channels(row.format), row.channels)
        << qcore::image::format_name(row.format);
    EXPECT_EQ(qcore::image::bytes_per_pixel(row.format),
              row.bytes_per_pixel)
        << qcore::image::format_name(row.format);
    EXPECT_EQ(qcore::image::channel_kind_of(row.format), row.kind)
        << qcore::image::format_name(row.format);
    EXPECT_EQ(qcore::image::is_premultiplied(row.format),
              row.premultiplied)
        << qcore::image::format_name(row.format);
    EXPECT_EQ(qcore::image::has_alpha(row.format), row.alpha)
        << qcore::image::format_name(row.format);
    EXPECT_FALSE(qcore::image::format_name(row.format).empty());
  }
}

TEST(ImagePixel, CreateRejectsZeroDimensions) {
  const auto zero_width = pixel_buffer::create(
      pixel_format::rgba8_unorm_premul, image_dimensions{0, 4});
  ASSERT_FALSE(zero_width.has_value());
  EXPECT_EQ(zero_width.error().code,
            qcore::image::errors::kImageInvalidDimensions);
  EXPECT_EQ(zero_width.error().category, "qcore.image");
  const auto zero_height = pixel_buffer::create(
      pixel_format::gray16_unorm, image_dimensions{4, 0});
  ASSERT_FALSE(zero_height.has_value());
  EXPECT_EQ(zero_height.error().code,
            qcore::image::errors::kImageInvalidDimensions);
}

TEST(ImagePixel, FromBytesRejectsWrongSize) {
  const std::vector<std::uint8_t> raw = {1, 2, 3};
  const auto buffer = pixel_buffer::from_bytes(
      pixel_format::rgba8_unorm_straight, image_dimensions{2, 2},
      to_bytes(raw));
  ASSERT_FALSE(buffer.has_value());
  EXPECT_EQ(buffer.error().code,
            qcore::image::errors::kImageBufferSizeMismatch);
}

TEST(ImagePixel, CreateZeroFillsAndReportsShape) {
  const auto buffer = pixel_buffer::create(
      pixel_format::rgba16_unorm_premul, image_dimensions{3, 2});
  ASSERT_TRUE(buffer.has_value()) << buffer.error().to_string();
  EXPECT_EQ(buffer.value().width(), 3U);
  EXPECT_EQ(buffer.value().height(), 2U);
  EXPECT_EQ(buffer.value().stride_bytes(), 24U);
  EXPECT_EQ(buffer.value().size_bytes(), 48U);
  for (const std::byte value : buffer.value().bytes()) {
    EXPECT_EQ(value, std::byte{0});
  }
}

TEST(ImagePixel, SameFormatConversionIsBitExact) {
  // A malformed premultiplied pixel (colour above alpha) and a
  // zero-alpha pixel: a same-format conversion must copy, not
  // unpremultiply and repremultiply.
  const pixel_buffer source = make_buffer(
      pixel_format::rgba8_unorm_premul, image_dimensions{2, 1},
      {200, 100, 50, 100, 90, 80, 70, 0});
  const auto converted =
      convert(source, pixel_format::rgba8_unorm_premul);
  ASSERT_TRUE(converted.has_value()) << converted.error().to_string();
  EXPECT_TRUE(converted.value() == source);
}

TEST(ImagePixel, SameFormatFloatCopyKeepsNanPayload) {
  std::vector<std::uint8_t> raw(16, 0);
  const std::uint32_t nan_bits = 0x7FC00001U;
  raw[0] = static_cast<std::uint8_t>(nan_bits & 0xFFU);
  raw[1] = static_cast<std::uint8_t>((nan_bits >> 8U) & 0xFFU);
  raw[2] = static_cast<std::uint8_t>((nan_bits >> 16U) & 0xFFU);
  raw[3] = static_cast<std::uint8_t>((nan_bits >> 24U) & 0xFFU);
  raw[12] = 0x00;
  raw[13] = 0x00;
  raw[14] = 0x80;
  raw[15] = 0x3F;
  const pixel_buffer source = make_buffer(
      pixel_format::rgba32_float_premul, image_dimensions{1, 1}, raw);
  const auto converted =
      convert(source, pixel_format::rgba32_float_premul);
  ASSERT_TRUE(converted.has_value()) << converted.error().to_string();
  EXPECT_TRUE(converted.value() == source);
}

TEST(ImagePixel, EveryFormatConvertsToEveryOther) {
  const std::array<pixel_format, 7> formats = {
      pixel_format::rgba8_unorm_premul, pixel_format::rgba8_unorm_straight,
      pixel_format::rgba16_unorm_premul,
      pixel_format::rgba16_unorm_straight,
      pixel_format::rgba32_float_premul, pixel_format::gray8_unorm,
      pixel_format::gray16_unorm};
  for (const pixel_format source_format : formats) {
    const std::size_t byte_count =
        std::size_t{3} * 2U * qcore::image::bytes_per_pixel(source_format);
    std::vector<std::uint8_t> raw(byte_count);
    for (std::size_t i = 0; i < byte_count; ++i) {
      raw[i] = static_cast<std::uint8_t>((i * 37U + 11U) % 256U);
    }
    const pixel_buffer source =
        make_buffer(source_format, image_dimensions{3, 2}, raw);
    for (const pixel_format destination : formats) {
      const auto converted = convert(source, destination);
      ASSERT_TRUE(converted.has_value())
          << qcore::image::format_name(source_format) << " -> "
          << qcore::image::format_name(destination) << ": "
          << converted.error().to_string();
      EXPECT_EQ(converted.value().format(), destination);
      EXPECT_EQ(converted.value().dimensions(),
                (image_dimensions{3, 2}));
      EXPECT_EQ(converted.value().size_bytes(),
                std::size_t{3} * 2U *
                    qcore::image::bytes_per_pixel(destination));
    }
  }
}

TEST(ImagePixel, EightToSixteenScalingIsExact) {
  std::vector<std::uint8_t> raw(256);
  for (std::uint32_t i = 0; i < 256; ++i) {
    raw[i] = static_cast<std::uint8_t>(i);
  }
  const pixel_buffer source =
      make_buffer(pixel_format::gray8_unorm, image_dimensions{256, 1}, raw);
  const auto converted = convert(source, pixel_format::gray16_unorm);
  ASSERT_TRUE(converted.has_value()) << converted.error().to_string();
  for (std::uint32_t i = 0; i < 256; ++i) {
    EXPECT_EQ(u16_at(converted.value(), static_cast<std::size_t>(i) * 2U),
              i * 257U)
        << "value " << i;
  }
}

TEST(ImagePixel, SixteenToEightUsesRoundingNotTruncation) {
  // 255 rounds to 1 (truncation >>8 gives 0); 65280 rounds to 254
  // (truncation gives 255). These two values prove rounding.
  const std::vector<std::uint32_t> values = {0, 255, 257, 32767, 32768,
                                             32896, 65280, 65535};
  const std::vector<std::uint32_t> expected = {0, 1, 1, 127, 128,
                                               128, 254, 255};
  const pixel_buffer source = make_buffer(
      pixel_format::gray16_unorm,
      image_dimensions{static_cast<std::uint32_t>(values.size()), 1},
      u16_bytes(values));
  const auto converted = convert(source, pixel_format::gray8_unorm);
  ASSERT_TRUE(converted.has_value()) << converted.error().to_string();
  for (std::size_t i = 0; i < values.size(); ++i) {
    EXPECT_EQ(byte_at(converted.value(), i), expected[i])
        << "value " << values[i];
  }
  EXPECT_NE(expected[1], values[1] >> 8U);
  EXPECT_NE(expected[6], values[6] >> 8U);
}

TEST(ImagePixel, RoundTrip8To16To8IsIdentity) {
  std::vector<std::uint8_t> raw(256);
  for (std::uint32_t i = 0; i < 256; ++i) {
    raw[i] = static_cast<std::uint8_t>(255U - i);
  }
  const pixel_buffer source =
      make_buffer(pixel_format::gray8_unorm, image_dimensions{256, 1}, raw);
  const auto widened = convert(source, pixel_format::gray16_unorm);
  ASSERT_TRUE(widened.has_value()) << widened.error().to_string();
  const auto narrowed =
      convert(widened.value(), pixel_format::gray8_unorm);
  ASSERT_TRUE(narrowed.has_value()) << narrowed.error().to_string();
  EXPECT_TRUE(narrowed.value() == source);
}

TEST(ImagePixel, PremultiplyVectors) {
  const pixel_buffer source8 = make_buffer(
      pixel_format::rgba8_unorm_straight, image_dimensions{1, 1},
      {200, 100, 50, 128});
  const auto premul8 = convert(source8, pixel_format::rgba8_unorm_premul);
  ASSERT_TRUE(premul8.has_value()) << premul8.error().to_string();
  EXPECT_EQ(byte_at(premul8.value(), 0), 100U);
  EXPECT_EQ(byte_at(premul8.value(), 1), 50U);
  EXPECT_EQ(byte_at(premul8.value(), 2), 25U);
  EXPECT_EQ(byte_at(premul8.value(), 3), 128U);

  const pixel_buffer source16 = make_buffer(
      pixel_format::rgba16_unorm_straight, image_dimensions{1, 1},
      u16_bytes({40000, 20000, 10000, 32768}));
  const auto premul16 =
      convert(source16, pixel_format::rgba16_unorm_premul);
  ASSERT_TRUE(premul16.has_value()) << premul16.error().to_string();
  EXPECT_EQ(u16_at(premul16.value(), 0), 20000U);
  EXPECT_EQ(u16_at(premul16.value(), 2), 10000U);
  EXPECT_EQ(u16_at(premul16.value(), 4), 5000U);
  EXPECT_EQ(u16_at(premul16.value(), 6), 32768U);
}

TEST(ImagePixel, UnpremultiplyVectorsAndClamps) {
  const pixel_buffer source = make_buffer(
      pixel_format::rgba16_unorm_premul, image_dimensions{3, 1},
      u16_bytes({20000, 10000, 5000, 32768, 100, 0, 0, 0, 60000, 0, 0,
                 30000}));
  const auto straight =
      convert(source, pixel_format::rgba16_unorm_straight);
  ASSERT_TRUE(straight.has_value()) << straight.error().to_string();
  EXPECT_EQ(u16_at(straight.value(), 0), 39999U);
  EXPECT_EQ(u16_at(straight.value(), 2), 20000U);
  EXPECT_EQ(u16_at(straight.value(), 4), 10000U);
  EXPECT_EQ(u16_at(straight.value(), 6), 32768U);
  // Alpha 0: colour reads as 0 even when the premultiplied pixel
  // illegally carries colour.
  EXPECT_EQ(u16_at(straight.value(), 8), 0U);
  EXPECT_EQ(u16_at(straight.value(), 14), 0U);
  // Colour above alpha clamps to full scale.
  EXPECT_EQ(u16_at(straight.value(), 16), 65535U);
  EXPECT_EQ(u16_at(straight.value(), 22), 30000U);
}

TEST(ImagePixel, CrossDepthPremultiplyChain) {
  const pixel_buffer source8 = make_buffer(
      pixel_format::rgba8_unorm_straight, image_dimensions{1, 1},
      {200, 100, 50, 128});
  const auto working = convert(source8, qcore::image::kWorkingFormat);
  ASSERT_TRUE(working.has_value()) << working.error().to_string();
  EXPECT_EQ(working.value().format(),
            pixel_format::rgba16_unorm_premul);
  EXPECT_EQ(u16_at(working.value(), 0), 25801U);
  EXPECT_EQ(u16_at(working.value(), 2), 12900U);
  EXPECT_EQ(u16_at(working.value(), 4), 6450U);
  EXPECT_EQ(u16_at(working.value(), 6), 32896U);

  const pixel_buffer source16 = make_buffer(
      pixel_format::rgba16_unorm_premul, image_dimensions{1, 1},
      u16_bytes({20000, 10000, 5000, 32768}));
  const auto display = convert(source16, qcore::image::kDisplayFormat);
  ASSERT_TRUE(display.has_value()) << display.error().to_string();
  EXPECT_EQ(display.value().format(), pixel_format::rgba8_unorm_premul);
  const auto straight8 =
      convert(source16, pixel_format::rgba8_unorm_straight);
  ASSERT_TRUE(straight8.has_value()) << straight8.error().to_string();
  EXPECT_EQ(byte_at(straight8.value(), 0), 156U);
  EXPECT_EQ(byte_at(straight8.value(), 1), 78U);
  EXPECT_EQ(byte_at(straight8.value(), 2), 39U);
  EXPECT_EQ(byte_at(straight8.value(), 3), 128U);
}

TEST(ImagePixel, GrayConversionVectors) {
  const pixel_buffer source = make_buffer(
      pixel_format::rgba8_unorm_straight, image_dimensions{4, 1},
      {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 10, 20, 30, 255});
  const auto gray = convert(source, pixel_format::gray8_unorm);
  ASSERT_TRUE(gray.has_value()) << gray.error().to_string();
  EXPECT_EQ(byte_at(gray.value(), 0), 54U);
  EXPECT_EQ(byte_at(gray.value(), 1), 182U);
  EXPECT_EQ(byte_at(gray.value(), 2), 18U);
  EXPECT_EQ(byte_at(gray.value(), 3), 19U);

  const pixel_buffer gray_source = make_buffer(
      pixel_format::gray8_unorm, image_dimensions{1, 1}, {128});
  const auto rgba =
      convert(gray_source, pixel_format::rgba8_unorm_straight);
  ASSERT_TRUE(rgba.has_value()) << rgba.error().to_string();
  EXPECT_EQ(byte_at(rgba.value(), 0), 128U);
  EXPECT_EQ(byte_at(rgba.value(), 1), 128U);
  EXPECT_EQ(byte_at(rgba.value(), 2), 128U);
  EXPECT_EQ(byte_at(rgba.value(), 3), 255U);

  const pixel_buffer red16 = make_buffer(
      pixel_format::rgba16_unorm_straight, image_dimensions{1, 1},
      u16_bytes({65535, 0, 0, 65535}));
  const auto gray16 = convert(red16, pixel_format::gray16_unorm);
  ASSERT_TRUE(gray16.has_value()) << gray16.error().to_string();
  EXPECT_EQ(u16_at(gray16.value(), 0), 13933U);
}

TEST(ImagePixel, FloatConversionVectors) {
  const pixel_buffer source = make_buffer(
      pixel_format::rgba8_unorm_straight, image_dimensions{1, 1},
      {128, 64, 32, 255});
  const auto floating = convert(source, pixel_format::rgba32_float_premul);
  ASSERT_TRUE(floating.has_value()) << floating.error().to_string();
  EXPECT_EQ(f32_at(floating.value(), 0),
            static_cast<float>(128.0 / 255.0));
  EXPECT_EQ(f32_at(floating.value(), 4), static_cast<float>(64.0 / 255.0));
  EXPECT_EQ(f32_at(floating.value(), 8), static_cast<float>(32.0 / 255.0));
  EXPECT_EQ(f32_at(floating.value(), 12), 1.0F);

  std::vector<std::uint8_t> raw(16, 0);
  write_float_at(raw, float_write{0, 0.5F});
  write_float_at(raw, float_write{4, 0.25F});
  write_float_at(raw, float_write{8, 0.125F});
  write_float_at(raw, float_write{12, 0.5F});
  const pixel_buffer float_source = make_buffer(
      pixel_format::rgba32_float_premul, image_dimensions{1, 1}, raw);
  const auto straight =
      convert(float_source, pixel_format::rgba8_unorm_straight);
  ASSERT_TRUE(straight.has_value()) << straight.error().to_string();
  EXPECT_EQ(byte_at(straight.value(), 0), 255U);
  EXPECT_EQ(byte_at(straight.value(), 1), 128U);
  EXPECT_EQ(byte_at(straight.value(), 2), 64U);
  EXPECT_EQ(byte_at(straight.value(), 3), 128U);
}

TEST(ImagePixel, FloatNonFiniteChannelsReadAsZero) {
  std::vector<std::uint8_t> raw(16, 0);
  write_float_at(raw, float_write{0, std::numeric_limits<float>::quiet_NaN()});
  write_float_at(raw, float_write{4, 0.25F});
  write_float_at(raw, float_write{8, 0.0F});
  write_float_at(raw, float_write{12, 1.0F});
  const pixel_buffer source = make_buffer(
      pixel_format::rgba32_float_premul, image_dimensions{1, 1}, raw);
  const auto straight =
      convert(source, pixel_format::rgba8_unorm_straight);
  ASSERT_TRUE(straight.has_value()) << straight.error().to_string();
  EXPECT_EQ(byte_at(straight.value(), 0), 0U);
  EXPECT_EQ(byte_at(straight.value(), 1), 64U);
  EXPECT_EQ(byte_at(straight.value(), 3), 255U);
}

TEST(ImagePixel, DitherIsOffByDefaultAndDeterministicWhenOn) {
  const pixel_buffer source = make_buffer(
      pixel_format::gray16_unorm, image_dimensions{8, 1},
      u16_bytes({32767, 32767, 32767, 32767, 32767, 32767, 32767,
                 32767}));
  const auto plain = convert(source, pixel_format::gray8_unorm);
  ASSERT_TRUE(plain.has_value()) << plain.error().to_string();
  for (std::size_t i = 0; i < 8; ++i) {
    EXPECT_EQ(byte_at(plain.value(), i), 127U);
  }
  convert_options options{};
  options.dither = true;
  const auto dithered =
      convert(source, pixel_format::gray8_unorm, options);
  ASSERT_TRUE(dithered.has_value()) << dithered.error().to_string();
  const std::array<std::uint32_t, 8> expected = {127, 128, 127, 128,
                                                 127, 128, 127, 128};
  for (std::size_t i = 0; i < expected.size(); ++i) {
    EXPECT_EQ(byte_at(dithered.value(), i), expected[i]) << "x " << i;
  }
  // Dithering never applies to the 16-bit working format.
  const pixel_buffer source8 = make_buffer(
      pixel_format::gray8_unorm, image_dimensions{4, 1},
      {10, 100, 200, 250});
  const auto widened_plain = convert(source8, pixel_format::gray16_unorm);
  const auto widened_dithered =
      convert(source8, pixel_format::gray16_unorm, options);
  ASSERT_TRUE(widened_plain.has_value());
  ASSERT_TRUE(widened_dithered.has_value());
  EXPECT_TRUE(widened_plain.value() == widened_dithered.value());
}

}  // namespace
