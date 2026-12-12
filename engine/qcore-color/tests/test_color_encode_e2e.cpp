// Portable tests for qcore-color still-image encoding and end-to-end
// real fixture pipeline (ORDER 64 Stages 6 & 7).
#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>

#include "qcore/color/encode.hpp"
#include "qcore/color/evaluator.hpp"
#include "qcore/color/preset.hpp"
#include "qcore/image/identify.hpp"

namespace {

using namespace qcore::color;

std::vector<std::uint8_t> read_fixture(const char* name) {
  const std::filesystem::path path =
      std::filesystem::path(QASSIMZ_IMAGE_FIXTURES_DIR) / name;
  std::ifstream in(path, std::ios::binary);
  EXPECT_TRUE(in.good()) << "failed to open fixture: " << path.string();
  return std::vector<std::uint8_t>((std::istreambuf_iterator<char>(in)),
                                   std::istreambuf_iterator<char>());
}

TEST(ColorEncode, AllSupportedStillFormatsDecodeBackWithExpectedBitDepth) {
  linear_image img;
  img.width = 16;
  img.height = 12;
  img.space = working_space::rec709;
  img.rgba.resize(std::size_t{16} * 12U * 4U);
  for (std::size_t p = 0; p < std::size_t{16} * 12U; ++p) {
    img.rgba[p * 4U + 0] = 0.25F;
    img.rgba[p * 4U + 1] = 0.50F;
    img.rgba[p * 4U + 2] = 0.75F;
    img.rgba[p * 4U + 3] = 1.0F;
  }

  struct target_case {
    const char* fmt;
    qcore::image::bit_depth expected_depth;
  };
  const target_case cases[] = {
      {"png16", qcore::image::bit_depth::bits16},
      {"png8", qcore::image::bit_depth::bits8},
      {"tiff16", qcore::image::bit_depth::bits16},
      {"psd16", qcore::image::bit_depth::bits16},
      {"psd32f", qcore::image::bit_depth::bits32},
      {"jpeg8", qcore::image::bit_depth::bits8},
  };

  for (const target_case& tc : cases) {
    output_descriptor desc;
    desc.format = tc.fmt;
    desc.space = working_space::rec709;
    desc.jpeg_quality = 92;

    const auto encoded = encode_output(img, desc);
    ASSERT_TRUE(encoded.has_value()) << tc.fmt << ": " << encoded.error().message;
    EXPECT_FALSE(encoded.value().bytes.empty()) << tc.fmt;

    const auto decoded = qcore::image::open_image_document(
        std::span<const std::uint8_t>(encoded.value().bytes.data(),
                                      encoded.value().bytes.size()));
    ASSERT_TRUE(decoded.has_value()) << tc.fmt << ": " << decoded.error().message;
    EXPECT_EQ(decoded.value().width, 16U) << tc.fmt;
    EXPECT_EQ(decoded.value().height, 12U) << tc.fmt;
    EXPECT_EQ(decoded.value().depth, tc.expected_depth) << tc.fmt;
  }
}

// The strip of a single-strip TIFF, read the way the file's own header says
// to: 'II' means every multi-byte field, image samples included, is
// little-endian. This is the specification's reading, not the writer's.
struct tiff_strip {
  std::vector<std::uint8_t> bytes;
  std::uint32_t samples_per_pixel = 0;
};

[[nodiscard]] tiff_strip read_single_strip(const std::vector<std::uint8_t>& file) {
  tiff_strip out;
  EXPECT_EQ(file.at(0), 'I');
  EXPECT_EQ(file.at(1), 'I');
  const auto rd32 = [&file](std::size_t off) {
    return static_cast<std::uint32_t>(file.at(off)) |
           (static_cast<std::uint32_t>(file.at(off + 1U)) << 8U) |
           (static_cast<std::uint32_t>(file.at(off + 2U)) << 16U) |
           (static_cast<std::uint32_t>(file.at(off + 3U)) << 24U);
  };
  const auto rd16 = [&file](std::size_t off) {
    return static_cast<std::uint16_t>(
        file.at(off) | (static_cast<std::uint16_t>(file.at(off + 1U)) << 8U));
  };
  const std::size_t ifd = rd32(4U);
  const std::size_t entries = rd16(ifd);
  std::uint32_t strip_offset = 0;
  std::uint32_t strip_length = 0;
  for (std::size_t i = 0; i < entries; ++i) {
    const std::size_t entry = ifd + 2U + (i * 12U);
    const std::uint16_t tag = rd16(entry);
    if (tag == 273U) {
      strip_offset = rd32(entry + 8U);
    } else if (tag == 279U) {
      strip_length = rd32(entry + 8U);
    } else if (tag == 277U) {
      out.samples_per_pixel = rd16(entry + 8U);
    }
  }
  // Widen each offset before adding: a cast on the sum would do the addition
  // in uint32_t and then widen it, which is what
  // bugprone-misplaced-widening-cast rejects.
  const auto strip_begin = static_cast<std::ptrdiff_t>(strip_offset);
  const auto strip_end = strip_begin + static_cast<std::ptrdiff_t>(strip_length);
  out.bytes.assign(file.begin() + strip_begin, file.begin() + strip_end);
  return out;
}

TEST(ColorEncode, Tiff16SamplesFollowTheDeclaredByteOrder) {
  // A 2x1 image: pixel 0 is linear 0.25 in red, pixel 1 is linear 0.50 in all
  // three channels. Rec.709 encoding gives 0.489940 -> 32,108 (0x7D6C) and
  // 0.705467 -> 46,236 (0xB49C) at 16 bits, so the two red samples are the
  // ones that show a byte swap: read the wrong way round they are 27,773
  // (0x6C7D) and 40,116 (0x9CB4).
  linear_image img;
  img.width = 2;
  img.height = 1;
  img.space = working_space::rec709;
  img.rgba = {0.25F, 0.0F, 0.0F, 1.0F, 0.50F, 0.50F, 0.50F, 1.0F};

  output_descriptor desc;
  desc.space = working_space::rec709;
  desc.format = "tiff16";
  const auto tiff = encode_output(img, desc);
  ASSERT_TRUE(tiff.has_value()) << tiff.error().message;
  const tiff_strip strip = read_single_strip(tiff.value().bytes);
  ASSERT_EQ(strip.samples_per_pixel, 4U);
  ASSERT_GE(strip.bytes.size(), 16U);
  const auto little_endian_sample = [&strip](std::size_t index) {
    return static_cast<std::uint16_t>(
        strip.bytes[index * 2U] |
        (static_cast<std::uint16_t>(strip.bytes[(index * 2U) + 1U]) << 8U));
  };
  // Samples are RGBA per pixel: index 0 is pixel 0 red, index 4 is pixel 1 red.
  EXPECT_EQ(little_endian_sample(0U), 32108U);
  EXPECT_EQ(little_endian_sample(4U), 46236U);

  // PNG and PSD both declare big-endian samples, and the same image through
  // those paths carries the same values, so all three containers agree on the
  // pixel rather than on each other's mistakes.
  desc.format = "png16";
  const auto png = encode_output(img, desc);
  ASSERT_TRUE(png.has_value()) << png.error().message;
  const auto png_doc = qcore::image::open_image_document(
      std::span<const std::uint8_t>(png.value().bytes.data(),
                                    png.value().bytes.size()));
  ASSERT_TRUE(png_doc.has_value()) << png_doc.error().message;
  const auto& png_pixels = png_doc.value().layers.at(0).pixels;
  ASSERT_GE(png_pixels.size(), 16U);
  EXPECT_EQ(png_pixels[0], 0x7DU);
  EXPECT_EQ(png_pixels[1], 0x6CU);
  EXPECT_EQ(png_pixels[8], 0xB4U);
  EXPECT_EQ(png_pixels[9], 0x9CU);

  desc.format = "psd16";
  const auto psd = encode_output(img, desc);
  ASSERT_TRUE(psd.has_value()) << psd.error().message;
  const auto psd_doc = qcore::image::open_image_document(
      std::span<const std::uint8_t>(psd.value().bytes.data(),
                                    psd.value().bytes.size()));
  ASSERT_TRUE(psd_doc.has_value()) << psd_doc.error().message;
  const auto& psd_pixels = psd_doc.value().layers.at(0).pixels;
  ASSERT_GE(psd_pixels.size(), 16U);
  EXPECT_EQ(psd_pixels[0], 0x7DU);
  EXPECT_EQ(psd_pixels[1], 0x6CU);

  // And the tree's own TIFF reader returns the same values the writer was
  // given: the round trip is not what this test proves, the declared order is,
  // but both have to hold.
  const auto tiff_doc = qcore::image::open_image_document(
      std::span<const std::uint8_t>(tiff.value().bytes.data(),
                                    tiff.value().bytes.size()));
  ASSERT_TRUE(tiff_doc.has_value()) << tiff_doc.error().message;
  const auto& tiff_pixels = tiff_doc.value().layers.at(0).pixels;
  ASSERT_GE(tiff_pixels.size(), 16U);
  EXPECT_EQ(tiff_pixels[0], 0x7DU);
  EXPECT_EQ(tiff_pixels[1], 0x6CU);
}

TEST(ColorEncode, EndToEndRealPsdFixtureWithCataloguePreset) {
  const auto psd_bytes = read_fixture("psd_groups.psd");
  ASSERT_FALSE(psd_bytes.empty());

  const auto doc = qcore::image::open_image_document(
      std::span<const std::uint8_t>(psd_bytes.data(), psd_bytes.size()));
  ASSERT_TRUE(doc.has_value()) << doc.error().to_string();

  const auto lin = linear_image_from_document(doc.value(), working_space::rec709);
  ASSERT_TRUE(lin.has_value()) << lin.error().to_string();

  const auto preset_opt = find_catalogue_preset("kodak_2383_print");
  if (!preset_opt.has_value()) {
    FAIL() << "catalogue preset kodak_2383_print not found";
    return;
  }
  const preset& target_preset = *preset_opt;

  const auto graded_a = evaluate_preset(lin.value(), target_preset);
  const auto graded_b = evaluate_preset(lin.value(), target_preset);
  ASSERT_TRUE(graded_a.has_value()) << graded_a.error().to_string();
  ASSERT_TRUE(graded_b.has_value()) << graded_b.error().to_string();

  const auto out_a = encode_output(graded_a.value(), target_preset.output);
  const auto out_b = encode_output(graded_b.value(), target_preset.output);
  ASSERT_TRUE(out_a.has_value()) << out_a.error().to_string();
  ASSERT_TRUE(out_b.has_value()) << out_b.error().to_string();
  EXPECT_EQ(out_a.value().bytes, out_b.value().bytes);

  const auto readback = qcore::image::open_image_document(
      std::span<const std::uint8_t>(out_a.value().bytes.data(),
                                    out_a.value().bytes.size()));
  ASSERT_TRUE(readback.has_value()) << readback.error().to_string();
  EXPECT_EQ(readback.value().width, lin.value().width);
  EXPECT_EQ(readback.value().height, lin.value().height);
  EXPECT_EQ(readback.value().depth, qcore::image::bit_depth::bits16);
}

}  // namespace
