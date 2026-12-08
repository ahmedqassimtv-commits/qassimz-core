// Shared helpers for the ORDER 55 PR2 decode tests.
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <vector>

#include "qcore/image/decode.hpp"

namespace qcore::image::test {

inline std::filesystem::path corpus_path(const char* file) {
    return std::filesystem::path(QASSIMZ_IMAGE_CORPUS_DIR) / file;
}

inline std::vector<std::byte> read_file_bytes(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::vector<std::byte> bytes;
    char buffer[8192];
    while (in.read(buffer, sizeof(buffer)) || in.gcount() > 0) {
        const auto count = static_cast<std::size_t>(in.gcount());
        for (std::size_t i = 0; i < count; ++i) {
            bytes.push_back(static_cast<std::byte>(buffer[i]));
        }
    }
    return bytes;
}

// FNV-1a 64-bit, matching the corpus generator's reference hashes.
inline std::uint64_t fnv1a(std::span<const std::byte> data) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (const std::byte value : data) {
        hash ^= static_cast<std::uint64_t>(std::to_integer<unsigned char>(value));
        hash *= 1099511628211ULL;
    }
    return hash;
}

inline std::uint64_t hash_pixels(const decoded_image& image) {
    const pixel_buffer& pixels = image.pixels();
    const std::span<const std::byte> bytes = pixels.bytes();
    const std::size_t row_bytes = static_cast<std::size_t>(image.width()) * 8U;
    std::uint64_t hash = 14695981039346656037ULL;
    for (std::uint32_t y = 0; y < image.height(); ++y) {
        const std::span<const std::byte> row = bytes.subspan(static_cast<std::size_t>(y) * pixels.stride_bytes(), row_bytes);
        for (const std::byte value : row) {
            hash ^= static_cast<std::uint64_t>(std::to_integer<unsigned char>(value));
            hash *= 1099511628211ULL;
        }
    }
    return hash;
}

inline std::uint16_t pixel_channel(const decoded_image& image, std::uint32_t x, std::uint32_t y, int channel) {
    const pixel_buffer& pixels = image.pixels();
    const std::span<const std::byte> bytes = pixels.bytes();
    const std::size_t offset = static_cast<std::size_t>(y) * pixels.stride_bytes() + static_cast<std::size_t>(x) * 8U + static_cast<std::size_t>(channel) * 2U;
    const auto lo = static_cast<std::uint16_t>(std::to_integer<unsigned char>(bytes[offset]));
    const auto hi = static_cast<std::uint16_t>(std::to_integer<unsigned char>(bytes[offset + 1]));
    return static_cast<std::uint16_t>(lo | (hi << 8));
}

}  // namespace qcore::image::test
