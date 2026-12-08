// ORDER 55 PR2 WebP decoder tests: VP8L/VP8 pixel-exactness against the
// libwebp reference hashes in the corpus table, alpha, ICCP, animation
// and EXIF/XMP preservation.
#include <gtest/gtest.h>

#include <cstring>

#include "corpus_expected.hpp"
#include "image_test_util.hpp"
#include "qcore/image/decode.hpp"
#include "qcore/image/errors.hpp"

namespace {
using namespace qcore::image;
using namespace qcore::image::test;

const corpus::corpus_case* find_case(const char* file) {
    for (const corpus::corpus_case& test_case : corpus::kCorpusCases) {
        if (std::strcmp(test_case.file, file) == 0) {
            return &test_case;
        }
    }
    return nullptr;
}

// One 8-bit channel and the alpha it is premultiplied by.
struct channel_alpha {
    std::uint32_t channel = 0;
    std::uint32_t alpha = 0;
};

std::uint16_t premul(channel_alpha sample) {
    const std::uint32_t c = sample.channel * 257U;
    const std::uint32_t a = sample.alpha * 257U;
    return static_cast<std::uint16_t>((c * a + 32767U) / 65535U);
}
}  // namespace

TEST(ImageWebp, LosslessHashesMatchReference) {
    for (const char* file : {"webp_lossless_rgb.webp", "webp_lossless_rgba.webp", "webp_lossless_palette.webp", "webp_lossless_small.webp"}) {
        SCOPED_TRACE(file);
        const corpus::corpus_case* expected = find_case(file);
        ASSERT_NE(expected, nullptr);
        const auto decoded = decode(corpus_path(file));
        ASSERT_TRUE(decoded.has_value()) << decoded.error().message;
        EXPECT_EQ(decoded.value().source(), source_format::webp);
        EXPECT_EQ(hash_pixels(decoded.value()), expected->hash);
    }
}

TEST(ImageWebp, LossyHashesMatchLibwebpReference) {
    for (const char* file : {"webp_lossy_q90.webp", "webp_lossy_alpha.webp"}) {
        SCOPED_TRACE(file);
        const corpus::corpus_case* expected = find_case(file);
        ASSERT_NE(expected, nullptr);
        const auto decoded = decode(corpus_path(file));
        ASSERT_TRUE(decoded.has_value()) << decoded.error().message;
        EXPECT_EQ(hash_pixels(decoded.value()), expected->hash);
    }
}

TEST(ImageWebp, AlphaPreservedExactly) {
    const auto decoded = decode(corpus_path("webp_lossless_rgba.webp"));
    ASSERT_TRUE(decoded.has_value()) << decoded.error().message;
    EXPECT_EQ(pixel_channel(decoded.value(), 0, 0, 3), 0U);
    EXPECT_EQ(pixel_channel(decoded.value(), 38, 0, 3), 65535U);
    const auto small = decode(corpus_path("webp_lossless_small.webp"));
    ASSERT_TRUE(small.has_value()) << small.error().message;
    EXPECT_EQ(pixel_channel(small.value(), 0, 0, 0), premul({10, 255}));
    EXPECT_EQ(pixel_channel(small.value(), 0, 0, 1), premul({200, 255}));
    EXPECT_EQ(pixel_channel(small.value(), 0, 0, 2), premul({30, 255}));
    EXPECT_EQ(pixel_channel(small.value(), 1, 0, 3), 128U * 257U);
    EXPECT_EQ(pixel_channel(small.value(), 1, 0, 0), premul({250, 128}));
    EXPECT_EQ(pixel_channel(small.value(), 2, 0, 0), 0U);
    EXPECT_EQ(pixel_channel(small.value(), 2, 0, 3), 0U);
    EXPECT_EQ(pixel_channel(small.value(), 2, 1, 0), premul({200, 50}));
    EXPECT_EQ(pixel_channel(small.value(), 2, 1, 1), premul({150, 50}));
    EXPECT_EQ(pixel_channel(small.value(), 2, 1, 2), premul({100, 50}));
}

TEST(ImageWebp, IccpExtractedByteIdentical) {
    const corpus::corpus_case* expected = find_case("webp_iccp.webp");
    ASSERT_NE(expected, nullptr);
    const auto decoded = decode(corpus_path("webp_iccp.webp"));
    ASSERT_TRUE(decoded.has_value()) << decoded.error().message;
    EXPECT_FALSE(decoded.value().assumed_srgb());
    EXPECT_EQ(decoded.value().embedded_profile().size(), expected->profile_size);
    EXPECT_EQ(fnv1a(decoded.value().embedded_profile()), expected->profile_hash);
    EXPECT_EQ(hash_pixels(decoded.value()), expected->hash);
}

TEST(ImageWebp, AnimationFirstFrame) {
    const corpus::corpus_case* expected = find_case("webp_animated.webp");
    ASSERT_NE(expected, nullptr);
    const auto decoded = decode(corpus_path("webp_animated.webp"));
    ASSERT_TRUE(decoded.has_value()) << decoded.error().message;
    EXPECT_EQ(decoded.value().frame_count(), 3U);
    EXPECT_TRUE(decoded.value().first_frame_only_applied());
    EXPECT_EQ(hash_pixels(decoded.value()), expected->hash);
}

TEST(ImageWebp, ExifXmpPreserved) {
    const auto decoded = decode(corpus_path("webp_exif_xmp.webp"));
    ASSERT_TRUE(decoded.has_value()) << decoded.error().message;
    EXPECT_EQ(decoded.value().exif().size(), corpus::kWebpExifSize);
    EXPECT_EQ(fnv1a(decoded.value().exif()), corpus::kWebpExifHash);
    EXPECT_EQ(decoded.value().xmp().size(), corpus::kWebpXmpSize);
    EXPECT_EQ(fnv1a(decoded.value().xmp()), corpus::kWebpXmpHash);
    EXPECT_EQ(decoded.value().orientation_reported(), 6U);
}

TEST(ImageWebp, TruncatedAndLyingRefused) {
    for (const char* file : {"webp_truncated.webp", "webp_lossy_truncated.webp"}) {
        SCOPED_TRACE(file);
        const auto decoded = decode_bytes(read_file_bytes(corpus_path(file)));
        ASSERT_FALSE(decoded.has_value());
        EXPECT_EQ(decoded.error().code, errors::kImageTruncatedFile) << decoded.error().message;
    }
    const auto lying = decode_bytes(read_file_bytes(corpus_path("webp_lying.webp")));
    ASSERT_FALSE(lying.has_value());
    EXPECT_EQ(lying.error().code, errors::kImageDecodedTooLarge);
}
