// qcore::image::ora_pdn — OpenRaster (.ora) and Paint.NET (.pdn) layered
// read/write codecs on pinned zlib + PNG (ORDER 56 Commit 6).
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

[[nodiscard]] qcore::result<image_document> decode_ora(
    std::span<const std::uint8_t> bytes);
[[nodiscard]] qcore::result<std::vector<std::uint8_t>> encode_ora(
    const image_document& doc);

[[nodiscard]] qcore::result<image_document> decode_pdn(
    std::span<const std::uint8_t> bytes);
[[nodiscard]] qcore::result<std::vector<std::uint8_t>> encode_pdn(
    const image_document& doc);

}  // namespace qcore::image
