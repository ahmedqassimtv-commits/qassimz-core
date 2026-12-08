// ORDER 55 PR2 corpus harness (rule 39): every corpus file decodes to the
// canonical working format with the reference pixel hash computed
// independently of the C++ decoder (see tests/corpus/README.md), and every
// truncated or dimension-lying file is refused with its named code.
#include <gtest/gtest.h>

#include "corpus_expected.hpp"
#include "image_test_util.hpp"
#include "qcore/image/decode.hpp"
#include "qcore/image/errors.hpp"

namespace {
using namespace qcore::image;
using namespace qcore::image::test;
}  // namespace

TEST(ImageCorpus, EveryCaseDecodesToCanonical) {
    for (const corpus::corpus_case& test_case : corpus::kCorpusCases) {
        SCOPED_TRACE(test_case.file);
        const auto decoded = decode(corpus_path(test_case.file));
        ASSERT_TRUE(decoded.has_value()) << decoded.error().message;
        const decoded_image& image = decoded.value();
        EXPECT_EQ(image.format(), pixel_format::rgba16_unorm_premul);
        EXPECT_EQ(image.source(), test_case.format);
        EXPECT_EQ(image.width(), test_case.width);
        EXPECT_EQ(image.height(), test_case.height);
        EXPECT_EQ(image.assumed_srgb(), test_case.assumed_srgb);
        EXPECT_EQ(image.frame_count(), test_case.frame_count);
        EXPECT_EQ(image.first_frame_only_applied(), test_case.frame_count > 1U);
        EXPECT_EQ(image.orientation_reported(), test_case.orientation_reported);
        EXPECT_FALSE(image.orientation_applied());
        if (test_case.has_profile) {
            EXPECT_EQ(image.embedded_profile().size(), test_case.profile_size);
            EXPECT_EQ(fnv1a(image.embedded_profile()), test_case.profile_hash);
        } else {
            EXPECT_TRUE(image.embedded_profile().empty());
        }
        EXPECT_EQ(hash_pixels(image), test_case.hash);
    }
}

TEST(ImageCorpus, NegativesRefusedWithNamedCodes) {
    for (const corpus::corpus_negative& test_case : corpus::kCorpusNegatives) {
        SCOPED_TRACE(test_case.file);
        const std::vector<std::byte> bytes = read_file_bytes(corpus_path(test_case.file));
        ASSERT_FALSE(bytes.empty());
        const auto decoded = decode_bytes(bytes);
        ASSERT_FALSE(decoded.has_value());
        EXPECT_EQ(decoded.error().code, test_case.error_code) << decoded.error().message;
    }
}
