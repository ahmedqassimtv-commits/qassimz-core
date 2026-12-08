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
