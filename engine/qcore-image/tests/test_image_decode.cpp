// ORDER 55 PR2 canonical decode entry tests (rules 38-39): content
// sniffing, refuse-before-allocation, truncation, timeout, orientation,
// ICC handling and PSD composite behaviour.
#include <gtest/gtest.h>

#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "corpus_expected.hpp"
#include "image_test_util.hpp"
#include "qcore/image/colour.hpp"
#include "qcore/image/decode.hpp"
#include "qcore/image/document.hpp"
#include "qcore/image/errors.hpp"
#include "qcore/image/identify.hpp"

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

std::vector<std::byte> strip_png_chunk(const std::vector<std::byte>& png, const char* wanted) {
    std::vector<std::byte> out(png.begin(), png.begin() + 8);
    std::size_t pos = 8;
    while (pos + 12 <= png.size()) {
        const auto length = (static_cast<std::uint32_t>(std::to_integer<unsigned char>(png[pos])) << 24U) |
                            (static_cast<std::uint32_t>(std::to_integer<unsigned char>(png[pos + 1])) << 16U) |
                            (static_cast<std::uint32_t>(std::to_integer<unsigned char>(png[pos + 2])) << 8U) |
                            static_cast<std::uint32_t>(std::to_integer<unsigned char>(png[pos + 3]));
        const std::size_t chunk_size = 12U + length;
        const bool drop = std::memcmp(png.data() + pos + 4, wanted, 4) == 0;
        if (!drop) {
            out.insert(out.end(), png.begin() + static_cast<std::ptrdiff_t>(pos), png.begin() + static_cast<std::ptrdiff_t>(pos + chunk_size));
        }
        pos += chunk_size;
    }
    return out;
}
}  // namespace

TEST(ImageDecode, ContentSniffingIgnoresExtension) {
    const std::vector<std::byte> bytes = read_file_bytes(corpus_path("png_rgba8.png"));
    ASSERT_FALSE(bytes.empty());
    const std::filesystem::path lying_name = std::filesystem::temp_directory_path() / "qassimz_sniff_test.tif";
    {
        std::ofstream out(lying_name, std::ios::binary);
        out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    const auto decoded = decode(lying_name);
    std::filesystem::remove(lying_name);
    ASSERT_TRUE(decoded.has_value()) << decoded.error().message;
    EXPECT_EQ(decoded.value().source(), source_format::png);
    const corpus::corpus_case* expected = find_case("png_rgba8.png");
    ASSERT_NE(expected, nullptr);
    EXPECT_EQ(hash_pixels(decoded.value()), expected->hash);
}

TEST(ImageDecode, UnknownMagicRefused) {
    const std::vector<std::byte> junk = {std::byte{0x51}, std::byte{0x41}, std::byte{0x53}, std::byte{0x53}, std::byte{0x49}, std::byte{0x4D}, std::byte{0x5A}};
    const auto decoded = decode_bytes(junk);
    ASSERT_FALSE(decoded.has_value());
    EXPECT_EQ(decoded.error().code, errors::kImageUnsupportedFormat);
}

TEST(ImageDecode, MultiFrameRefusedWhenNotFirstOnly) {
    decode_options options;
    options.first_frame_only = false;
    for (const char* file : {"tiff_multipage.tif", "png_apng.png", "webp_animated.webp", "png_rgba8.png"}) {
        SCOPED_TRACE(file);
        const auto decoded = decode(corpus_path(file), options);
        ASSERT_FALSE(decoded.has_value());
        EXPECT_EQ(decoded.error().code, errors::kImageMultiFrameUnsupported);
    }
}

TEST(ImageDecode, TimeoutWithFakeClock) {
    const auto start = std::chrono::steady_clock::now();
    int calls = 0;
    decode_options options;
    options.now = [&calls, start]() {
        ++calls;
        return calls == 1 ? start : start + std::chrono::milliseconds(3000);
    };
    const auto decoded = decode(corpus_path("png_rgba8.png"), options);
    ASSERT_FALSE(decoded.has_value());
    EXPECT_EQ(decoded.error().code, errors::kImageDecodeTimeout);
}

TEST(ImageDecode, FileTooLargeRefusedBeforeReading) {
    const std::filesystem::path sparse = std::filesystem::temp_directory_path() / "qassimz_sparse_test.bin";
    {
        std::ofstream out(sparse, std::ios::binary);
        out.put('x');
    }
    std::filesystem::resize_file(sparse, 1073741824ULL + 1ULL);
    const auto decoded = decode(sparse);
    std::filesystem::remove(sparse);
    ASSERT_FALSE(decoded.has_value());
    EXPECT_EQ(decoded.error().code, errors::kImageFileTooLarge);
}

TEST(ImageDecode, RefuseBeforeAllocationCustomCaps) {
    const corpus::corpus_case* expected = find_case("png_rgba8.png");
    ASSERT_NE(expected, nullptr);
    const std::uint64_t canonical_bytes = static_cast<std::uint64_t>(expected->width) * expected->height * 8U;
    decode_options at_cap;
    at_cap.max_decoded_bytes = canonical_bytes;
    const auto ok = decode(corpus_path("png_rgba8.png"), at_cap);
    ASSERT_TRUE(ok.has_value()) << ok.error().message;
    EXPECT_EQ(hash_pixels(ok.value()), expected->hash);
    decode_options under_cap;
    under_cap.max_decoded_bytes = canonical_bytes - 8U;
    const auto too_large = decode(corpus_path("png_rgba8.png"), under_cap);
    ASSERT_FALSE(too_large.has_value());
    EXPECT_EQ(too_large.error().code, errors::kImageDecodedTooLarge);
    decode_options narrow;
    narrow.max_dimension = expected->width - 1U;
    const auto too_wide = decode(corpus_path("png_rgba8.png"), narrow);
    ASSERT_FALSE(too_wide.has_value());
    EXPECT_EQ(too_wide.error().code, errors::kImageDimensionTooLarge);
}

TEST(ImageDecode, ZeroAndOverflowDimensionsRefused) {
    std::vector<std::byte> zero = read_file_bytes(corpus_path("png_rgba8.png"));
    ASSERT_GT(zero.size(), 24U);
    zero[16] = std::byte{0};
    zero[17] = std::byte{0};
    zero[18] = std::byte{0};
    zero[19] = std::byte{0};
    const auto zero_decoded = decode_bytes(zero);
    ASSERT_FALSE(zero_decoded.has_value());
    EXPECT_EQ(zero_decoded.error().code, errors::kImageDimensionTooLarge);
    std::vector<std::byte> huge = read_file_bytes(corpus_path("png_rgba8.png"));
    for (std::size_t i = 16; i < 24; ++i) {
        huge[i] = std::byte{0xFF};
    }
    decode_options options;
    options.max_dimension = 0xFFFFFFFFU;
    const auto huge_decoded = decode_bytes(huge, options);
    ASSERT_FALSE(huge_decoded.has_value());
    EXPECT_EQ(huge_decoded.error().code, errors::kImageSizeOverflow);
}

TEST(ImageDecode, OrientationReportedAndApplied) {
    const auto plain = decode(corpus_path("tiff_orientation6.tif"));
    ASSERT_TRUE(plain.has_value()) << plain.error().message;
    EXPECT_EQ(plain.value().orientation_reported(), 6U);
    EXPECT_FALSE(plain.value().orientation_applied());
    EXPECT_EQ(plain.value().width(), 26U);
    EXPECT_EQ(plain.value().height(), 14U);
    decode_options options;
    options.apply_orientation = true;
    const auto applied = decode(corpus_path("tiff_orientation6.tif"), options);
    ASSERT_TRUE(applied.has_value()) << applied.error().message;
    EXPECT_EQ(applied.value().orientation_reported(), 6U);
    EXPECT_TRUE(applied.value().orientation_applied());
    EXPECT_EQ(applied.value().width(), corpus::kOrientation6AppliedWidth);
    EXPECT_EQ(applied.value().height(), corpus::kOrientation6AppliedHeight);
    EXPECT_EQ(hash_pixels(applied.value()), corpus::kOrientation6AppliedHash);
}

TEST(ImageDecode, IccTransformAppliedAndProfilePreserved) {
    const std::vector<std::byte> bytes = read_file_bytes(corpus_path("png_iccp.png"));
    const auto decoded = decode_bytes(bytes);
    ASSERT_TRUE(decoded.has_value()) << decoded.error().message;
    EXPECT_FALSE(decoded.value().assumed_srgb());
    const corpus::corpus_case* expected = find_case("png_iccp.png");
    ASSERT_NE(expected, nullptr);
    EXPECT_EQ(decoded.value().embedded_profile().size(), expected->profile_size);
    EXPECT_EQ(fnv1a(decoded.value().embedded_profile()), expected->profile_hash);
    EXPECT_EQ(hash_pixels(decoded.value()), expected->hash);
    // The same pixels without the iCCP chunk decode untagged and differ,
    // proving the transform ran (known-vector hash above pins the result).
    const std::vector<std::byte> untagged = strip_png_chunk(bytes, "iCCP");
    const auto plain = decode_bytes(untagged);
    ASSERT_TRUE(plain.has_value()) << plain.error().message;
    EXPECT_TRUE(plain.value().assumed_srgb());
    EXPECT_NE(hash_pixels(plain.value()), expected->hash);
}

TEST(ImageDecode, PsdCompositeWithLayeredAccessIntact) {
    const std::vector<std::byte> bytes = read_file_bytes(corpus_path("psd_groups.psd"));
    std::vector<std::uint8_t> raw(bytes.size());
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        raw[i] = std::to_integer<std::uint8_t>(bytes[i]);
    }
    const auto document = open_image_document(raw);
    ASSERT_TRUE(document.has_value()) << document.error().message;
    EXPECT_EQ(document.value().width, 200U);
    EXPECT_EQ(document.value().height, 200U);
    ASSERT_FALSE(document.value().layers.empty());
    const auto decoded = decode_bytes(bytes);
    ASSERT_TRUE(decoded.has_value()) << decoded.error().message;
    EXPECT_EQ(decoded.value().source(), source_format::psd);
    const corpus::corpus_case* expected = find_case("psd_groups.psd");
    ASSERT_NE(expected, nullptr);
    EXPECT_EQ(hash_pixels(decoded.value()), expected->hash);
}

TEST(ImageDecode, DecodeBytesMatchesPath) {
    for (const char* file : {"png_rgba8.png", "webp_lossy_q90.webp", "tiff_rgb16.tif"}) {
        SCOPED_TRACE(file);
        const auto by_path = decode(corpus_path(file));
        const auto by_bytes = decode_bytes(read_file_bytes(corpus_path(file)));
        ASSERT_TRUE(by_path.has_value()) << by_path.error().message;
        ASSERT_TRUE(by_bytes.has_value()) << by_bytes.error().message;
        EXPECT_EQ(hash_pixels(by_path.value()), hash_pixels(by_bytes.value()));
    }
}

TEST(ImageDecode, WebpDocumentRouting) {
    const std::vector<std::byte> bytes = read_file_bytes(corpus_path("webp_lossless_rgb.webp"));
    std::vector<std::uint8_t> raw(bytes.size());
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        raw[i] = std::to_integer<std::uint8_t>(bytes[i]);
    }
    EXPECT_EQ(identify_format(raw), format_id::webp);
    EXPECT_EQ(format_name(format_id::webp), "webp");
    const auto document = open_image_document(raw);
    ASSERT_TRUE(document.has_value()) << document.error().message;
    EXPECT_EQ(document.value().source_format, format_id::webp);
    ASSERT_EQ(document.value().layers.size(), 1U);
    EXPECT_EQ(document.value().layers[0].name, "Background");
    EXPECT_EQ(document.value().width, 41U);
    EXPECT_EQ(document.value().height, 27U);
}

TEST(ImageDecode, MissingFileRefused) {
    const auto decoded = decode(std::filesystem::temp_directory_path() / "qassimz_no_such_file.png");
    ASSERT_FALSE(decoded.has_value());
    EXPECT_EQ(decoded.error().code, errors::kImageDecodeFailed);
}
