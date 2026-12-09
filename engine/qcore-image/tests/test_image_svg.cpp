// Portable tests for bounded SVG import and renderer (ORDER 56 Commit 8).
#include <gtest/gtest.h>

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "image_test_util.hpp"
#include "qcore/image/decode.hpp"
#include "qcore/image/document.hpp"
#include "qcore/image/format_errors.hpp"
#include "qcore/image/svg.hpp"

namespace {

using qcore::image::format_id;
using qcore::image::import_svg;
using qcore::image::test::pixel_channel;

std::vector<std::byte> bytes_of(std::string_view text) {
  std::vector<std::byte> bytes;
  bytes.reserve(text.size());
  for (const char ch : text) {
    bytes.push_back(static_cast<std::byte>(static_cast<unsigned char>(ch)));
  }
  return bytes;
}

TEST(ImageSvg, RendersShapesPathsGradientsAndClipPathWithinTolerance) {
  const std::string svg =
      "<svg width=\"16\" height=\"16\">"
      "<defs>"
      "<linearGradient id=\"g1\">"
      "<stop offset=\"0%\" stop-color=\"#ff0000\" />"
      "<stop offset=\"100%\" stop-color=\"#0000ff\" />"
      "</linearGradient>"
      "<clipPath id=\"c1\"><rect x=\"0\" y=\"0\" width=\"8\" height=\"16\" /></clipPath>"
      "</defs>"
      "<rect x=\"0\" y=\"0\" width=\"16\" height=\"16\" fill=\"url(#g1)\" />"
      "<g transform=\"translate(2,2)\">"
      "<rect x=\"0\" y=\"0\" width=\"10\" height=\"4\" fill=\"#00ff00\" clip-path=\"url(#c1)\" />"
      "</g>"
      "<path d=\"M 10 10 L 15 10 L 15 15 L 10 15 Z\" fill=\"#ffffff\" />"
      "</svg>";

  auto res = import_svg(std::span<const std::uint8_t>(
      reinterpret_cast<const std::uint8_t*>(svg.data()), svg.size()));
  ASSERT_TRUE(res.has_value()) << res.error().to_string();
  const auto& doc = res.value();
  EXPECT_EQ(doc.source_format, format_id::svg);
  EXPECT_EQ(doc.width, 16U);
  EXPECT_EQ(doc.height, 16U);
  const auto& px = doc.layers[0].pixels;

  // Pixel (0, 0) from linearGradient: near pure red.
  EXPECT_GT(px[0], 230U);
  EXPECT_LT(px[2], 30U);
  // Pixel (3, 3) inside translated green rect & inside clipPath (x < 8): pure green.
  const std::size_t p33 = (std::size_t{3} * 16U + 3U) * 4U;
  EXPECT_EQ(px[p33 + 0U], 0U);
  EXPECT_EQ(px[p33 + 1U], 255U);
  EXPECT_EQ(px[p33 + 2U], 0U);
  // Pixel (10, 3) clipped out by clipPath (x >= 8): gradient, NOT green.
  const std::size_t p10_3 = (std::size_t{3} * 16U + 10U) * 4U;
  EXPECT_EQ(px[p10_3 + 1U], 0U);
  // Pixel (12, 12) inside white path polygon: pure white.
  const std::size_t p12 = (std::size_t{12} * 16U + 12U) * 4U;
  EXPECT_EQ(px[p12 + 0U], 255U);
  EXPECT_EQ(px[p12 + 1U], 255U);
  EXPECT_EQ(px[p12 + 2U], 255U);
}

TEST(ImageSvg, DocumentIsReadOnlyAndPreservesUnrepresentedElementsVerbatim) {
  const std::string svg =
      "<svg width=\"8\" height=\"8\">"
      "<defs><filter id=\"f1\"><feGaussianBlur stdDeviation=\"2\" /></filter></defs>"
      "<rect x=\"0\" y=\"0\" width=\"8\" height=\"8\" fill=\"#112233\" />"
      "<foreignObject x=\"0\" y=\"0\" width=\"4\" height=\"4\" />"
      "</svg>";

  auto res = import_svg(std::span<const std::uint8_t>(
      reinterpret_cast<const std::uint8_t*>(svg.data()), svg.size()));
  ASSERT_TRUE(res.has_value());
  const auto& doc = res.value();
  EXPECT_TRUE(doc.read_only);
  EXPECT_FALSE(doc.read_only_warning.empty());
  EXPECT_GE(doc.preserved_blocks.size(), 2U);
  bool saw_foreign = false;
  for (const auto& blk : doc.preserved_blocks) {
    const std::string s(blk.bytes.begin(), blk.bytes.end());
    if (s.find("foreignObject") != std::string::npos) {
      saw_foreign = true;
    }
  }
  EXPECT_TRUE(saw_foreign);
}

TEST(ImageSvg, RendersCurveCommandsAndRelativeHV) {
  // Exercises cubic (C/c, S/s), quadratic (Q/q, T/t), elliptical arc (A/a),
  // and relative horizontal/vertical (h/v) commands.
  const std::string svg =
      "<svg width=\"32\" height=\"32\">"
      "<path d=\"M 4 4 C 12 4, 20 4, 28 4 S 28 12, 28 16 "
      "Q 28 24, 20 28 T 12 28 "
      "A 4 4 0 0 1 4 24 v -10 h 0 Z\" fill=\"#ff0000\" />"
      "</svg>";
  auto res = import_svg(std::span<const std::uint8_t>(
      reinterpret_cast<const std::uint8_t*>(svg.data()), svg.size()));
  ASSERT_TRUE(res.has_value()) << res.error().to_string();
  const auto& doc = res.value();
  // No unsupported path command warnings should be emitted for valid curves.
  EXPECT_EQ(doc.read_only_warning.find("unsupported command"), std::string::npos);
  // Center pixel (16, 16) is well inside the closed curved shape: pure red.
  const std::size_t mid = (std::size_t{16} * 32U + 16U) * 4U;
  EXPECT_EQ(doc.layers[0].pixels[mid + 0U], 255U);
  EXPECT_EQ(doc.layers[0].pixels[mid + 1U], 0U);
  EXPECT_EQ(doc.layers[0].pixels[mid + 2U], 0U);
  // Corner pixel (0, 0) is outside the shape: transparent.
  EXPECT_EQ(doc.layers[0].pixels[3U], 0U);
}

TEST(ImageSvg, UnsupportedPathCommandRaisesVisibleWarningAndPreservesPath) {
  const std::string svg =
      "<svg width=\"16\" height=\"16\">"
      "<path d=\"M 2 2 X 10 10 L 14 14 Z\" fill=\"#00ff00\" />"
      "</svg>";
  auto res = import_svg(std::span<const std::uint8_t>(
      reinterpret_cast<const std::uint8_t*>(svg.data()), svg.size()));
  ASSERT_TRUE(res.has_value()) << res.error().to_string();
  const auto& doc = res.value();
  EXPECT_TRUE(doc.read_only);
  EXPECT_NE(doc.read_only_warning.find("unsupported command"), std::string::npos);
  bool preserved_path = false;
  for (const auto& blk : doc.preserved_blocks) {
    if (blk.scope == "svg_unsupported_path_command") {
      preserved_path = true;
    }
  }
  EXPECT_TRUE(preserved_path);
}


// ORDER 66 (image audit follow-up): the same document cut at every byte offset
// is refused every time, and the document it was cut from still decodes to its
// expected pixels. The sweep is the point of the test: one hand-picked
// truncation can pass by accident when the cut happens to land on a tag
// boundary, and that is exactly the case a rasterizer used to accept.
TEST(ImageSvg, TruncationAtEveryOffsetIsRefusedAndTheCompleteDocumentDecodes) {
  const std::string complete =
      "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"8\" height=\"8\">"
      "<rect x=\"0\" y=\"0\" width=\"4\" height=\"4\" fill=\"#ff0000\"/>"
      "</svg>";

  const auto whole = qcore::image::decode_bytes(bytes_of(complete));
  ASSERT_TRUE(whole.has_value()) << whole.error().to_string();
  EXPECT_EQ(whole.value().width(), 8U);
  EXPECT_EQ(whole.value().height(), 8U);
  // Inside the red rect: opaque red. Outside it: still transparent.
  EXPECT_EQ(pixel_channel(whole.value(), 1U, 1U, 0), 65535U);
  EXPECT_EQ(pixel_channel(whole.value(), 1U, 1U, 1), 0U);
  EXPECT_EQ(pixel_channel(whole.value(), 1U, 1U, 2), 0U);
  EXPECT_EQ(pixel_channel(whole.value(), 1U, 1U, 3), 65535U);
  EXPECT_EQ(pixel_channel(whole.value(), 6U, 6U, 3), 0U);

  for (std::size_t cut = 1U; cut < complete.size(); ++cut) {
    const std::string prefix = complete.substr(0U, cut);
    SCOPED_TRACE("truncated after byte " + std::to_string(cut));
    const auto decoded = qcore::image::decode_bytes(bytes_of(prefix));
    ASSERT_FALSE(decoded.has_value()) << "rasterized a document truncated after byte " << cut;
    // A prefix too short to identify as SVG at all is refused by the content
    // sniff; once the document is recognisably SVG, the refusal is truncation.
    const bool identifiable = prefix.find("<svg") != std::string::npos;
    const int expected = identifiable ? qcore::image::errors::kImageTruncatedFile
                                      : qcore::image::errors::kImageUnsupportedFormat;
    EXPECT_EQ(decoded.error().code, expected) << decoded.error().message;
  }
}

// A tree that cannot be completed is a file-level refusal. Unclosed and
// unbalanced tags are structure defects, not a style choice: the renderer used
// to drop every element after the bad tag and return what was left as a small
// image, which is the same silent-wrong-data failure as a truncated file.
TEST(ImageSvg, UnbalancedOrIncompleteStructureIsRefused) {
  const char* const kMalformed[] = {
      // <g> never closed.
      "<svg width=\"8\" height=\"8\"><g><rect x=\"0\" y=\"0\" width=\"4\" height=\"4\"/></svg>",
      // Closing tag with no open element.
      "<svg width=\"8\" height=\"8\"></g><rect x=\"0\" y=\"0\" width=\"4\" height=\"4\"/></svg>",
      // <rect> never closed.
      "<svg width=\"8\" height=\"8\"><rect x=\"0\" y=\"0\" width=\"4\" height=\"4\"></svg>",
      // Closing tag that does not match the open element.
      "<svg width=\"8\" height=\"8\"><g></g2></svg>",
      // Two root elements: not one tree.
      "<svg width=\"8\" height=\"8\"><rect x=\"0\" y=\"0\" width=\"4\" height=\"4\"/></svg><svg width=\"4\" height=\"4\"/>",
  };
  for (const char* document : kMalformed) {
    SCOPED_TRACE(document);
    const auto decoded = qcore::image::decode_bytes(bytes_of(document));
    ASSERT_FALSE(decoded.has_value()) << "accepted a document whose element tree never closes";
    EXPECT_EQ(decoded.error().code, qcore::image::errors::kImageDecodeFailed)
        << decoded.error().message;
  }

  // A document that ends inside a comment is cut short, not unbalanced, and
  // carries the truncation code.
  const auto comment =
      qcore::image::decode_bytes(bytes_of("<svg width=\"8\" height=\"8\"><!-- note</svg>"));
  ASSERT_FALSE(comment.has_value());
  EXPECT_EQ(comment.error().code, qcore::image::errors::kImageTruncatedFile)
      << comment.error().message;
}

// Strictness stops at structure. Unknown elements and attributes, missing
// optional attributes, comments, a DOCTYPE and a processing instruction are all
// legitimate SVG and still decode; only an incomplete or unbalanced tree is
// refused.
TEST(ImageSvg, OptionalAndUnknownMarkupStaysAccepted) {
  const std::string svg =
      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
      "<!DOCTYPE svg PUBLIC \"-//W3C//DTD SVG 1.1//EN\" "
      "\"http://www.w3.org/Graphics/SVG/1.1/DTD/svg11.dtd\">"
      "<svg width=\"8\" height=\"8\">"
      "<!-- a comment, then an element the renderer does not know -->"
      "<vendor:thing data-extra=\"1\">"
      "<rect width=\"4\" height=\"4\" fill=\"#ff0000\"/>"
      "</vendor:thing>"
      "</svg>";
  const auto decoded = qcore::image::decode_bytes(bytes_of(svg));
  ASSERT_TRUE(decoded.has_value()) << decoded.error().to_string();
  EXPECT_EQ(decoded.value().width(), 8U);
  EXPECT_EQ(decoded.value().height(), 8U);
  EXPECT_EQ(pixel_channel(decoded.value(), 1U, 1U, 0), 65535U);
  EXPECT_EQ(pixel_channel(decoded.value(), 1U, 1U, 3), 65535U);
  EXPECT_EQ(pixel_channel(decoded.value(), 6U, 6U, 3), 0U);
}
}  // namespace
