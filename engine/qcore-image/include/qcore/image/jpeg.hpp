// qcore::image::jpeg — from-scratch JPEG baseline/progressive decoder and
// baseline encoder (ORDER 56 Commit 3). No third-party JPEG library.
// Supports baseline sequential & progressive Huffman decode, restart markers,
// 4:4:4 / 4:2:2 / 4:2:0 chroma subsampling, verbatim Exif & ICC preservation,
// and byte-identical pass-through on unmodified save.
#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "qcore/image/document.hpp"
#include "qcore/result.hpp"

namespace qcore::image {

struct jpeg_encode_options {
  int quality = 90;
  bool subsample_420 = false;
  std::uint16_t restart_interval = 0;
};

[[nodiscard]] qcore::result<image_document> decode_jpeg(
    std::span<const std::uint8_t> bytes);

[[nodiscard]] qcore::result<std::vector<std::uint8_t>> encode_jpeg(
    const image_document& doc,
    jpeg_encode_options options = {});

}  // namespace qcore::image
