// Internal pinned-zlib compression/decompression helpers shared by PNG,
// PSD/PSB ZIP channels, TIFF Deflate, ORA, PDN, KRA, XCF, and PDF.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "qcore/result.hpp"

namespace qcore::image::detail {

inline constexpr std::size_t kMaxInflateBytes =
    std::size_t{512} * std::size_t{1024} * std::size_t{1024};

[[nodiscard]] qcore::result<std::vector<std::uint8_t>> zlib_compress(
    std::span<const std::uint8_t> input);

[[nodiscard]] qcore::result<std::vector<std::uint8_t>> zlib_decompress(
    std::span<const std::uint8_t> input,
    std::size_t max_output = kMaxInflateBytes);

[[nodiscard]] qcore::result<std::vector<std::uint8_t>> raw_deflate(
    std::span<const std::uint8_t> input);

[[nodiscard]] qcore::result<std::vector<std::uint8_t>> raw_inflate(
    std::span<const std::uint8_t> input,
    std::size_t max_output = kMaxInflateBytes);

[[nodiscard]] qcore::result<std::vector<std::uint8_t>> gzip_compress(
    std::span<const std::uint8_t> input);

[[nodiscard]] qcore::result<std::vector<std::uint8_t>> gzip_decompress(
    std::span<const std::uint8_t> input,
    std::size_t max_output = kMaxInflateBytes);

[[nodiscard]] std::uint32_t compute_crc32(std::span<const std::uint8_t> data);

}  // namespace qcore::image::detail
