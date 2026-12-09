// Reference pixel hashes for the generated WebP fixtures in tests/corpus.
//
// These numbers were produced outside this engine, by libwebp 1.6.0 as
// shipped in Pillow 12.3.0, and then converted to the canonical working
// format by a separate Python implementation of the documented rule: each
// 8-bit channel is widened to 16 bits (value * 257), the colour channels are
// premultiplied by alpha as (c * a + 32767) / 65535, the pixel is stored as
// little-endian R, G, B, A uint16, and the rows are hashed with FNV-1a 64.
// That is the same canonical rule image_test_util.hpp implements in
// hash_pixels(), but the numbers below were not produced by this engine.
//
// The fixtures cover the lossy paths that the checked-in corpus did not:
// more than one macroblock row (the above-right prediction case), a width
// that is not a multiple of 16, and a height that is not a multiple of 16.
// The test that uses these numbers needs nothing but the files and the
// numbers: no libwebp, no Pillow, no new dependency.
#pragma once

#include <cstdint>

#include "qcore/image/decode.hpp"

namespace qcore::image::corpus {

struct webp_reference_case {
    const char* file;
    std::uint32_t width;
    std::uint32_t height;
    std::uint64_t hash;
};

inline constexpr webp_reference_case kWebpReferenceCases[] = {
    {"ref_lossy_gradient_48x32_q90.webp", 48U, 32U, 0xa87c1572ea470047ULL},
    {"ref_lossy_noise_64x64_q50.webp", 64U, 64U, 0xb28ccf17aadd0a59ULL},
    {"ref_lossy_edge_33x17_q90.webp", 33U, 17U, 0xcd940fc6365ccda1ULL},
    {"ref_lossy_checker_48x32_q100.webp", 48U, 32U, 0x1e4da604f7711089ULL},
    {"ref_lossless_rgb_41x27.webp", 41U, 27U, 0xa938e8ab49d0300bULL},
    {"ref_lossless_alpha_17x13.webp", 17U, 13U, 0x3361de084b5be8adULL},
    {"ref_lossless_alpha_15x16.webp", 15U, 16U, 0x4cb867755b4822c0ULL},
    {"cc0_1_q10.webp", 640U, 360U, 0xd57b263c818eccdfULL},
    {"cc0_1_q50.webp", 640U, 360U, 0xa671f8265e6698efULL},
    {"cc0_1_q90.webp", 640U, 360U, 0xb07d6d8cd0c8c69dULL},
    {"cc0_2_q10.webp", 640U, 554U, 0x5c9b6458da57520dULL},
    {"cc0_2_q50.webp", 640U, 554U, 0x78877623b687e6f1ULL},
    {"cc0_2_q90.webp", 640U, 554U, 0xd5e81c2808053371ULL},
    {"cc0_4_q10.webp", 640U, 426U, 0x9dd502f746a02dd9ULL},
    {"cc0_4_q50.webp", 640U, 426U, 0x2330fb1b615eee09ULL},
    {"cc0_4_q90.webp", 640U, 426U, 0x4613c23b232d0733ULL},
    {"crop0_q10.webp", 200U, 150U, 0xdef98df79327f619ULL},
    {"forged_dequant_overflow.webp", 16U, 16U, 0xb159168e7563cf25ULL},
};

// A VP8 payload cut short inside the bitstream, with the RIFF and chunk
// sizes repaired so the container still parses. The reference decoder
// refuses these bytes; so must this one.
inline constexpr const char* kWebpTruncatedBitstream = "webp_vp8_truncated.webp";

}  // namespace qcore::image::corpus
