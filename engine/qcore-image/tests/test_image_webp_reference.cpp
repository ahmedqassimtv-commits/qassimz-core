// Differential WebP tests against reference hashes produced by libwebp.
//
// The hashes in webp_reference_expected.hpp were computed by libwebp 1.6.0
// (through Pillow 12.3.0) from the fixtures in tests/corpus, so a failure
// here means this decoder disagrees with the reference decoder on pixels, not
// that a fixture drifted. No reference library is linked: the numbers are
// checked in.
//
// These cases exist because the checked-in corpus only covers lossy images
// whose second macroblock row uses 16x16 prediction, which hid two defects
// the wider set exposes: the above-right samples of the rightmost 4x4 block,
// and prediction reading loop-filtered samples from the macroblock row above.
#include <gtest/gtest.h>

#include <cstring>

#include "corpus_expected.hpp"
#include "image_test_util.hpp"
#include "qcore/image/decode.hpp"
#include "qcore/image/errors.hpp"
#include "webp_reference_expected.hpp"

namespace {
using namespace qcore::image;
using namespace qcore::image::test;

const corpus::webp_reference_case* find_reference(const char* file) {
    for (const corpus::webp_reference_case& test_case : corpus::kWebpReferenceCases) {
        if (std::strcmp(test_case.file, file) == 0) {
            return &test_case;
        }
    }
    return nullptr;
}

void check_hash(const char* file) {
    SCOPED_TRACE(file);
    const corpus::webp_reference_case* expected = find_reference(file);
    ASSERT_NE(expected, nullptr);
    const auto decoded = decode(corpus_path(file));
    ASSERT_TRUE(decoded.has_value()) << decoded.error().message;
    EXPECT_EQ(decoded.value().source(), source_format::webp);
    EXPECT_EQ(decoded.value().width(), expected->width);
    EXPECT_EQ(decoded.value().height(), expected->height);
    EXPECT_EQ(hash_pixels(decoded.value()), expected->hash);
}
}  // namespace

TEST(ImageWebpReference, LossyMatchesLibwebp) {
    for (const char* file : {"ref_lossy_gradient_48x32_q90.webp", "ref_lossy_noise_64x64_q50.webp",
                             "ref_lossy_edge_33x17_q90.webp", "ref_lossy_checker_48x32_q100.webp"}) {
        check_hash(file);
    }
}

TEST(ImageWebpReference, LosslessMatchesLibwebp) {
    for (const char* file : {"ref_lossless_rgb_41x27.webp", "ref_lossless_alpha_17x13.webp",
                             "ref_lossless_alpha_15x16.webp"}) {
        check_hash(file);
    }
}

// Real photographs, CC0, encoded by reference cwebp 1.6.0 (provenance and
// SHA-256 for each file in corpus/REAL_IMAGE_SOURCES.md). These are the corpus
// fixtures that exercise macroblocks whose coded skip flag is 0 but whose
// coefficients all decode to zero: RFC 6386 section 15.1 filters the internal
// edges only for intra 4x4 macroblocks and macroblocks carrying non-zero
// coefficients, so those macroblocks get their macroblock edges filtered and
// their subblock edges left alone.
TEST(ImageWebpReference, RealPhotographsMatchLibwebp) {
    for (const char* file : {"cc0_1_q10.webp", "cc0_1_q50.webp", "cc0_1_q90.webp", "cc0_2_q10.webp",
                             "cc0_2_q50.webp", "cc0_2_q90.webp", "cc0_4_q10.webp", "cc0_4_q50.webp",
                             "cc0_4_q90.webp", "crop0_q10.webp"}) {
        check_hash(file);
    }
}

// A forged 16x16 stream whose Y2 coefficients, once dequantised, leave int16
// (1500 * 314 and -2114 * 243 at quantiser index 127). No encoder produces
// such a stream. libwebp 1.6.0 stores the product in an int16_t and keeps the
// low 16 bits (vp8_dec.c lines 476 and 506); this decoder must decode the same
// pixels. Provenance and the generator are in corpus/README.md.
TEST(ImageWebpReference, ForgedDequantOverflowMatchesLibwebp) {
    check_hash("forged_dequant_overflow.webp");
}

TEST(ImageWebpReference, DimensionsMatchReference) {
    for (const corpus::webp_reference_case& test_case : corpus::kWebpReferenceCases) {
        SCOPED_TRACE(test_case.file);
        const auto decoded = decode(corpus_path(test_case.file));
        ASSERT_TRUE(decoded.has_value()) << decoded.error().message;
        EXPECT_EQ(decoded.value().width(), test_case.width);
        EXPECT_EQ(decoded.value().height(), test_case.height);
    }
}

TEST(ImageWebpReference, TruncatedBitstreamIsRefused) {
    const std::vector<std::byte> bytes = read_file_bytes(corpus_path(corpus::kWebpTruncatedBitstream));
    ASSERT_FALSE(bytes.empty());
    const auto decoded = decode_bytes(bytes);
    ASSERT_FALSE(decoded.has_value()) << "a VP8 payload truncated inside the bitstream decoded as a valid image";
    EXPECT_EQ(decoded.error().code, errors::kImageTruncatedFile) << decoded.error().message;
}
