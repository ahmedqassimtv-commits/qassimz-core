// qcore::image::psd — PSD (v1) and PSB (v2, 64-bit) layered reader/writer
// (ORDER 56 Commit 4, Phases A–C).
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

struct psd_encode_options {
  bool psb = false;  // true => version 2 (64-bit offsets), false => PSD v1
};

[[nodiscard]] qcore::result<image_document> decode_psd(
    std::span<const std::uint8_t> bytes);

[[nodiscard]] qcore::result<std::vector<std::uint8_t>> encode_psd(
    const image_document& doc,
    psd_encode_options options = {});

// Shared helpers reused by Photoshop-layered TIFF (tag 37724).
[[nodiscard]] qcore::result<std::vector<layer>> decode_psd_layer_block(
    std::span<const std::uint8_t> layer_info_bytes,
    bool is_psb,
    bit_depth depth,
    color_mode mode);

[[nodiscard]] qcore::result<std::vector<std::uint8_t>> encode_psd_layer_block(
    const std::vector<layer>& layers,
    bool is_psb,
    bit_depth depth,
    color_mode mode);

}  // namespace qcore::image
