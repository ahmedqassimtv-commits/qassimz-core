// SPDX-License-Identifier: Proprietary
// qcore-image: WebP decoder interface (RFC 9649 container, VP8L lossless
// and VP8 lossy keyframe; ORDER 55 rule 38, PR 2). WebP is the one new
// decoder in PR 2; the other gate formats reuse the #86 codecs through
// the decode layer.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/result.hpp"

namespace qcore::image::detail {

struct webp_limits {
    std::uint32_t max_dimension = 300000;
    std::uint64_t max_decoded_bytes = 268435456;
};

// Declared canvas dimensions and frame count, read from container and
// bitstream headers without decoding pixels. The decode layer runs the
// refuse-before-allocation gate on these values before decode_webp()
// allocates anything.
struct webp_probe {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t frame_count = 1;
};

result<webp_probe> probe_webp(std::span<const std::uint8_t> bytes);

struct webp_decoded {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    // Straight-alpha RGBA, 8 bits per channel, row-major, no padding.
    std::vector<std::uint8_t> rgba;
    std::vector<std::byte> icc_profile;
    std::vector<std::byte> exif;
    std::vector<std::byte> xmp;
    std::uint32_t frame_count = 1;
    bool has_alpha = false;
};

// Decode the first frame of a WebP file (simple or extended container,
// lossy VP8 keyframe or lossless VP8L, with ALPH alpha, ICCP profile and
// EXIF/XMP chunks). Refusals use the image error codes: truncated input
// is kImageTruncatedFile, an invalid bitstream is kImageDecodeFailed, and
// declared dimensions are refused through the shared limits gate before
// the output buffer is allocated.
result<webp_decoded> decode_webp(std::span<const std::uint8_t> bytes,
                                 const webp_limits& limits);

// Size of a decoded frame, so the two dimensions cannot be passed in the
// wrong order.
struct webp_size {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

// VP8L bitstream decode.
// Returns straight-alpha RGBA8 pixels. alpha_used reports the bitstream
// alpha flag; when it is false the alpha channel is opaque.
result<std::vector<std::uint8_t>> decode_vp8l(std::span<const std::uint8_t> bitstream,
                                              const webp_limits& limits, webp_size& size,
                                              bool& alpha_used);

// ALPH alpha data coded as VP8L: the same image stream as decode_vp8l
// but without the 5-byte signature and dimension header; the frame
// dimensions are known from the enclosing VP8 frame. Returns one
// alpha byte per pixel (the VP8L green channel), before alpha filtering.
result<std::vector<std::uint8_t>> decode_vp8l_alpha(std::span<const std::uint8_t> bitstream,
                                                     const webp_limits& limits,
                                                     std::uint32_t width, std::uint32_t height);

// VP8 lossy keyframe decode. Returns straight-alpha RGBA8 pixels with
// opaque alpha; the caller applies ALPH alpha when present. The loop
// filter is implemented in full (RFC 6386 section 15), and YUV-to-RGB
// conversion with fancy chroma upsampling follows the reference decoder
// (libwebp). The corpus hashes pin the decoded pixels of the corpus files
// only; agreement with libwebp on images outside the corpus is covered by
// tests/test_image_webp_reference.cpp, whose expected values are hashes
// produced by libwebp for a generated image set and checked in as numbers.
result<std::vector<std::uint8_t>> decode_vp8(std::span<const std::uint8_t> bitstream,
                                             const webp_limits& limits,
                                             std::uint32_t& width, std::uint32_t& height);

}  // namespace qcore::image::detail
