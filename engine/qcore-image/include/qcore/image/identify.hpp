// qcore::image::identify — bounded magic-byte format identification and
// preserve-only handling for EPS, AI, INDD, and Camera RAW (ORDER 56 Commit 10).
// Reads at most 64 KiB, never trusts file extensions, and never parses
// recognise-and-preserve-only formats.
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "qcore/image/document.hpp"
#include "qcore/result.hpp"

namespace qcore::image {

struct preserved_format_result {
  format_id format = format_id::unknown;
  std::string status;  // "recognised, preserved, not rendered"
  std::vector<std::uint8_t> preserved_bytes;
};

// Bounded magic-byte identification (<= 64 KiB inspected). Never trusts
// file extensions and never throws.
[[nodiscard]] format_id identify_format(std::span<const std::uint8_t> bytes);

[[nodiscard]] bool is_preserve_only_format(format_id id);

// For EPS, AI, INDD, and Camera RAW (DNG/CR2/NEF/ARW): returns byte-identical
// preserved bytes with status "recognised, preserved, not rendered" without
// attempting to parse.
[[nodiscard]] qcore::result<preserved_format_result> preserve_unrendered_format(
    std::span<const std::uint8_t> bytes);

// Unified opener: dispatches supported formats to their decoder/importer and
// refuses EPS/AI/INDD/RAW with errors::kRecognisedNotRendered
// ("recognised, preserved, not rendered") without ever attempting to parse.
[[nodiscard]] qcore::result<image_document> open_image_document(
    std::span<const std::uint8_t> bytes);

}  // namespace qcore::image
