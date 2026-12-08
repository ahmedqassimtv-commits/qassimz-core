// Portable tests for PDF import and minimal export writer (ORDER 56 Commit 9).
#include <gtest/gtest.h>

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "qcore/image/document.hpp"
#include "qcore/image/pdf.hpp"

namespace {

using qcore::image::bit_depth;
using qcore::image::color_mode;
using qcore::image::export_pdf;
using qcore::image::format_id;
using qcore::image::image_document;
using qcore::image::import_pdf;
using qcore::image::layer;
using qcore::image::layer_kind;
using qcore::image::pdf_structure_summary;

image_document make_page(std::uint32_t w, std::uint32_t h, std::uint8_t fill) {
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
  l.pixels.assign(static_cast<std::size_t>(w) * h * 3U, fill);
  doc.layers.push_back(std::move(l));
  return doc;
}

TEST(ImagePdf, MinimalExportAndOwnStructuralImportRoundTripMultiPage) {
  const std::vector<image_document> pages = {
      make_page(4, 3, 0x22U),
      make_page(4, 3, 0xAAU),
  };
  auto exported = export_pdf(pages);
  ASSERT_TRUE(exported.has_value()) << exported.error().to_string();

  pdf_structure_summary summary;
  auto imported = import_pdf(exported.value(), &summary);
  ASSERT_TRUE(imported.has_value()) << imported.error().to_string();
  EXPECT_EQ(summary.header_version, "%PDF-1.4");
  EXPECT_TRUE(summary.has_trailer_root);
  EXPECT_EQ(summary.page_count, 2U);
  EXPECT_EQ(summary.xref_entries, 9U);

  const auto& doc = imported.value();
  EXPECT_EQ(doc.source_format, format_id::pdf);
  ASSERT_EQ(doc.layers.size(), 2U);
  EXPECT_EQ(doc.layers[0].pixels, pages[0].layers[0].pixels);
  EXPECT_EQ(doc.layers[1].pixels, pages[1].layers[0].pixels);
}

TEST(ImagePdf, ImportsEditableTextContentFromPageStream) {
  const std::string pdf =
      "%PDF-1.4\n"
      "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n"
      "2 0 obj\n<< /Type /Pages /Count 1 /Kids [3 0 R] >>\nendobj\n"
      "3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 4 0 R >>\nendobj\n"
      "4 0 obj\n<< /Length 26 >>\nstream\nBT /F1 12 Tf (Hello PDF) Tj ET\nendstream\nendobj\n";
  // Build accurate xref for the fixture.
  const std::size_t o1 = pdf.find("1 0 obj");
  const std::size_t o2 = pdf.find("2 0 obj");
  const std::size_t o3 = pdf.find("3 0 obj");
  const std::size_t o4 = pdf.find("4 0 obj");
  const std::size_t xref_off = pdf.size();
  auto pad10 = [](std::size_t v) {
    std::string s = std::to_string(v);
    return std::string(10U - s.size(), '0') + s;
  };
  const std::string full =
      pdf + "xref\n0 5\n0000000000 65535 f \n" + pad10(o1) + " 00000 n \n" +
      pad10(o2) + " 00000 n \n" + pad10(o3) + " 00000 n \n" + pad10(o4) +
      " 00000 n \ntrailer\n<< /Size 5 /Root 1 0 R >>\nstartxref\n" +
      std::to_string(xref_off) + "\n%%EOF\n";

  pdf_structure_summary summary;
  auto res = import_pdf(
      std::span<const std::uint8_t>(
          reinterpret_cast<const std::uint8_t*>(full.data()), full.size()),
      &summary);
  ASSERT_TRUE(res.has_value()) << res.error().to_string();
  EXPECT_EQ(summary.page_count, 1U);
  const auto* txt = res.value().find_layer_by_name("PDF Text");
  ASSERT_NE(txt, nullptr);
  EXPECT_EQ(txt->kind, layer_kind::text);
  ASSERT_TRUE(txt->text.has_value());
  if (txt->text.has_value()) { EXPECT_EQ(txt->text->text, "Hello PDF"); }
}

}  // namespace
