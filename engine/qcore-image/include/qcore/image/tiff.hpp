// qcore::image::tiff — baseline (stripped & tiled) and Photoshop-layered
// (tag 37724) TIFF read/write codec (ORDER 56 Commit 5).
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

struct tiff_encode_options {
  bool tiled = false;
  std::uint32_t tile_size = 16;
  bool compress_deflate = false;
};

[[nodiscard]] qcore::result<image_document> decode_tiff(
    std::span<const std::uint8_t> bytes);

[[nodiscard]] qcore::result<std::vector<std::uint8_t>> encode_tiff(
    const image_document& doc,
    tiff_encode_options options = {});

}  // namespace qcore::image
