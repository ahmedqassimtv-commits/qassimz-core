// Portable tests for bounded magic-byte identification and preserve-only
// EPS, AI, INDD, and Camera RAW handling (ORDER 56 Commit 10).
#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "qcore/image/document.hpp"
#include "qcore/image/format_errors.hpp"
#include "qcore/image/identify.hpp"

namespace {

using qcore::image::format_id;
using qcore::image::identify_format;
using qcore::image::is_preserve_only_format;
using qcore::image::open_image_document;
using qcore::image::preserve_unrendered_format;

std::vector<std::uint8_t> str_bytes(const std::string& s) {
  return std::vector<std::uint8_t>(s.begin(), s.end());
}

TEST(ImageIdentify, IdentifiesAllFormatsFromMagicBytesIgnoringExtension) {
  // Even if a caller names a file "photo.png", magic bytes decide the format.
  const std::vector<std::uint8_t> jpeg_disguised_as_png = {
      0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x10};
  EXPECT_EQ(identify_format(jpeg_disguised_as_png), format_id::jpeg);

  const std::vector<std::uint8_t> png_sig = {
      0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
  EXPECT_EQ(identify_format(png_sig), format_id::png);

  EXPECT_EQ(identify_format(std::vector<std::uint8_t>{'8', 'B', 'P', 'S', 0, 1}),
            format_id::psd);
  EXPECT_EQ(identify_format(std::vector<std::uint8_t>{'8', 'B', 'P', 'S', 0, 2}),
            format_id::psb);
  EXPECT_EQ(identify_format(str_bytes("PDN3xxx")), format_id::pdn);
  EXPECT_EQ(identify_format(str_bytes("gimp xcf v011")), format_id::xcf);
  EXPECT_EQ(identify_format(str_bytes("%PDF-1.7\n1 0 obj")), format_id::pdf);
  EXPECT_EQ(identify_format(str_bytes("<svg width=\"4\" height=\"4\"/>")),
            format_id::svg);
  EXPECT_EQ(identify_format(std::vector<std::uint8_t>{'I', 'I', 42, 0, 8, 0, 0, 0}),
            format_id::tiff);
}

TEST(ImageIdentify, EpsAiInddRawCarryRoundTripByteIdenticalAndRefuseParse) {
  // Build minimal magic-byte fixtures for EPS, AI, INDD, DNG, CR2, NEF, ARW.
  const std::vector<std::uint8_t> eps_ascii =
      str_bytes("%!PS-Adobe-3.0 EPSF-3.0\n%%EOF\n");
  const std::vector<std::uint8_t> ai_pdf =
      str_bytes("%PDF-1.5\n%Adobe Illustrator 24.0\n%%AIPrivateData\n");
  const std::vector<std::uint8_t> indd = {
      0x06, 0x06, 0xED, 0xF5, 0xD8, 0x1D, 0x46, 0xE5,
      0xBD, 0x31, 0xEF, 0xE7, 0xFE, 0x74, 0xB7, 0x1D, 1, 2, 3, 4};
  const std::vector<std::uint8_t> cr2 = {
      'I', 'I', 42, 0, 16, 0, 0, 0, 'C', 'R', 2, 0, 0, 0, 0, 0};
  // DNG: TIFF LE header with IFD0 at offset 8 containing 1 tag = 50706 (0xC612)
  const std::vector<std::uint8_t> dng = {
      'I', 'I', 42, 0, 8, 0, 0, 0, 1, 0, 0x12, 0xC6, 1, 0, 4, 0, 0, 0, 1, 4, 0, 0};
  std::vector<std::uint8_t> nef = {'I', 'I', 42, 0, 8, 0, 0, 0};
  const std::string nikon = "NIKON CORPORATION";
  nef.insert(nef.end(), nikon.begin(), nikon.end());
  std::vector<std::uint8_t> arw = {'I', 'I', 42, 0, 8, 0, 0, 0};
  const std::string sony = "SONY";
  arw.insert(arw.end(), sony.begin(), sony.end());

  const std::vector<std::pair<format_id, std::vector<std::uint8_t>>> cases = {
      {format_id::eps, eps_ascii}, {format_id::ai, ai_pdf},
      {format_id::indd, indd},     {format_id::raw_cr2, cr2},
      {format_id::raw_dng, dng},   {format_id::raw_nef, nef},
      {format_id::raw_arw, arw},
  };

  for (const auto& [expected_id, data] : cases) {
    EXPECT_EQ(identify_format(data), expected_id);
    EXPECT_TRUE(is_preserve_only_format(expected_id));

    // Carry round-trip is byte-identical.
    auto pres = preserve_unrendered_format(data);
    ASSERT_TRUE(pres.has_value());
    EXPECT_EQ(pres.value().format, expected_id);
    EXPECT_EQ(pres.value().status, "recognised, preserved, not rendered");
    EXPECT_EQ(pres.value().preserved_bytes, data);

    // Opening returns "recognised, preserved, not rendered" and never parses.
    auto opened = open_image_document(data);
    ASSERT_FALSE(opened.has_value());
    EXPECT_EQ(opened.error().code, qcore::image::errors::kRecognisedNotRendered);
    EXPECT_EQ(opened.error().message, "recognised, preserved, not rendered");
  }
}

TEST(ImageIdentify, UnknownBytesReturnUnknownWithoutError) {
  const std::vector<std::uint8_t> junk = {0x00, 0x11, 0x22, 0x33, 0x44, 0x55};
  EXPECT_EQ(identify_format(junk), format_id::unknown);
  EXPECT_FALSE(is_preserve_only_format(format_id::unknown));
}

}  // namespace
