// qcore::image::png — PNG read/write codec on pinned zlib (ORDER 56 Commit 2).
// Supports 8-bit and 16-bit samples, RGB/RGBA/Grayscale/Grayscale+Alpha,
// indexed read, Adam7 interlaced read, and verbatim preservation of ICC,
// Exif, and unknown ancillary chunks.
#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "qcore/image/document.hpp"
#include "qcore/result.hpp"

namespace qcore::image {

[[nodiscard]] qcore::result<image_document> decode_png(
    std::span<const std::uint8_t> bytes);

[[nodiscard]] qcore::result<std::vector<std::uint8_t>> encode_png(
    const image_document& doc);

}  // namespace qcore::image
