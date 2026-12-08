// SPDX-License-Identifier: Proprietary
// qcore-image: decode resource limits (ORDER 55 rule 39, PR 2).
//
// Rule 39 requires a truncated or dimension-lying file to be refused with
// its own named code before an allocation. Every decoder path reached from
// decode() therefore checks the declared dimensions against these limits
// with overflow-checked arithmetic before any pixel buffer is allocated:
// the canonical decode layer performs the check on the declared header
// dimensions before it invokes a format codec, and the WebP decoder
// performs the same check on its own declared dimensions before it
// allocates its output buffer. The public defaults in decode.hpp mirror
// these constants; decode.cpp static_asserts that the two cannot drift.
#pragma once

#include <cstdint>

#include "qcore/error.hpp"
#include "qcore/result.hpp"
#include "qcore/image/errors.hpp"

namespace qcore::image::detail {

// Largest width or height (pixels) a decode may declare. Matches the
// document-model ceiling the #86 codecs already enforce, so the canonical
// layer never admits a document the model would refuse.
inline constexpr std::uint32_t kImageMaxDimension = 300000;

// Largest decoded canonical pixel buffer (bytes): 256 MiB. At 8 bytes per
// canonical rgba16 pixel this admits 33,554,432 pixels (for example
// 8192 x 4096) and refuses anything larger before allocation.
inline constexpr std::uint64_t kImageMaxDecodedBytes = 268435456;

// Frames decoded per container in v1: always the first frame. A container
// with more frames reports the true frame_count and sets
// first_frame_only_applied; asking for multi-frame decode is refused with
// kImageMultiFrameUnsupported until a later PR.
inline constexpr std::uint32_t kImageMaxFramesRead = 1;

// Wall-clock budget for one decode, measured through the injected clock in
// decode_options at stage boundaries. Exceeding it is kImageDecodeTimeout.
inline constexpr std::uint32_t kImageDecodeTimeBudgetMs = 2000;

// Largest input file decode(path) will read: four times the decoded cap
// (1 GiB). The path entry stats the file first and refuses a larger file
// with kImageFileTooLarge before reading it, so a hostile path cannot force
// an unbounded read; a legitimate file whose decoded form fits the cap is
// far below this bound even stored uncompressed at 16 bits per channel.
inline constexpr std::uint64_t kImageMaxFileBytes = kImageMaxDecodedBytes * 4;

// Overflow-checked decoded-size gate shared by every decoder path.
// Returns the decoded byte count for width x height at bytes_per_pixel,
// or the named refusal: kImageDimensionTooLarge when a dimension exceeds
// max_dimension, kImageSizeOverflow when the product cannot be represented,
// kImageDecodedTooLarge when the product exceeds max_decoded_bytes. The
// check runs before allocation on every path that calls it.
// Everything the gate needs for one decode: the declared extent, the working
// pixel size, and the two limits it enforces.
struct decode_extent {
    std::uint64_t width = 0;
    std::uint64_t height = 0;
    std::uint64_t bytes_per_pixel = 0;
    std::uint32_t max_dimension = 0;
    std::uint64_t max_decoded_bytes = 0;
};

inline result<std::uint64_t> checked_decoded_bytes(const decode_extent& extent) {
    const std::uint64_t width = extent.width;
    const std::uint64_t height = extent.height;
    const std::uint64_t bytes_per_pixel = extent.bytes_per_pixel;
    const std::uint32_t max_dimension = extent.max_dimension;
    const std::uint64_t max_decoded_bytes = extent.max_decoded_bytes;
    if (width == 0 || height == 0) {
        return result<std::uint64_t>::err(make_error(errors::kImageDimensionTooLarge,
                                          "declared image dimension is zero", "image"));
    }
    if (width > max_dimension || height > max_dimension) {
        return result<std::uint64_t>::err(make_error(errors::kImageDimensionTooLarge,
                                          "declared image dimension exceeds the decode limit", "image"));
    }
    if (bytes_per_pixel == 0 || width > UINT64_MAX / height) {
        return result<std::uint64_t>::err(make_error(errors::kImageSizeOverflow,
                                          "declared image size overflows 64-bit arithmetic", "image"));
    }
    const std::uint64_t pixels = width * height;
    if (pixels > UINT64_MAX / bytes_per_pixel) {
        return result<std::uint64_t>::err(make_error(errors::kImageSizeOverflow,
                                          "declared image size overflows 64-bit arithmetic", "image"));
    }
    const std::uint64_t bytes = pixels * bytes_per_pixel;
    if (bytes > max_decoded_bytes) {
        return result<std::uint64_t>::err(make_error(errors::kImageDecodedTooLarge,
                                          "declared decoded size exceeds the decode limit", "image"));
    }
    return result<std::uint64_t>::ok(bytes);
}

}  // namespace qcore::image::detail
