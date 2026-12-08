// qcore::image::pdf — PDF structural import and minimal raster export writer
// (ORDER 56 Commit 9). No third-party PDF parser.
// Ported and adapted to C++20 under Apache-2.0 from pinned commit
// 45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a (see LICENSE-APACHE, NOTICE,
// ATTRIBUTION.md). Modified for qcore::image::image_document.
#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "qcore/image/document.hpp"
#include "qcore/result.hpp"

namespace qcore::image {

struct pdf_structure_summary {
  std::string header_version;
  std::size_t xref_entries = 0;
  std::size_t page_count = 0;
  bool has_trailer_root = false;
};

[[nodiscard]] qcore::result<image_document> import_pdf(
    std::span<const std::uint8_t> bytes,
    pdf_structure_summary* summary_out = nullptr);

[[nodiscard]] qcore::result<std::vector<std::uint8_t>> export_pdf(
    const std::vector<image_document>& pages);

}  // namespace qcore::image
