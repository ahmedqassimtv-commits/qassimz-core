// Shared helpers for the ORDER 55 PR2 decode tests.
#pragma once

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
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

// Minimal STORED-only ZIP writer for malformed-input tests (ORDER 66): the
// KRA and ORA readers take their document XML out of a ZIP entry, so a
// negative test needs an archive no encoder would produce. The reader accepts
// both methods; STORED keeps the builder short.
inline std::uint32_t crc32_of(std::string_view data) {
    std::uint32_t crc = 0xFFFFFFFFU;
    for (const char ch : data) {
        crc ^= static_cast<std::uint32_t>(static_cast<unsigned char>(ch));
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1U) ^ (0xEDB88320U & (0U - (crc & 1U)));
        }
    }
    return ~crc;
}

inline void append_le16(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
}

inline void append_le32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
}

inline std::vector<std::uint8_t> build_stored_zip(
    const std::vector<std::pair<std::string, std::string>>& entries) {
    struct central_record {
        std::string name;
        std::uint32_t crc;
        std::uint32_t size;
        std::uint32_t offset;
    };
    std::vector<std::uint8_t> out;
    std::vector<central_record> central;
    for (const auto& entry : entries) {
        const std::uint32_t crc = crc32_of(entry.second);
        const auto offset = static_cast<std::uint32_t>(out.size());
        append_le32(out, 0x04034B50U);  // local file header
        append_le16(out, 20U);          // version needed
        append_le16(out, 0U);           // flags
        append_le16(out, 0U);           // method: STORED
        append_le16(out, 0U);           // time
        append_le16(out, 0U);           // date
        append_le32(out, crc);
        append_le32(out, static_cast<std::uint32_t>(entry.second.size()));
        append_le32(out, static_cast<std::uint32_t>(entry.second.size()));
        append_le16(out, static_cast<std::uint32_t>(entry.first.size()));
        append_le16(out, 0U);  // extra length
        out.insert(out.end(), entry.first.begin(), entry.first.end());
        out.insert(out.end(), entry.second.begin(), entry.second.end());
        central.push_back(central_record{entry.first, crc,
                                         static_cast<std::uint32_t>(entry.second.size()),
                                         offset});
    }
    const auto central_offset = static_cast<std::uint32_t>(out.size());
    for (const auto& record : central) {
        append_le32(out, 0x02014B50U);  // central directory header
        append_le16(out, 20U);          // version made by
        append_le16(out, 20U);          // version needed
        append_le16(out, 0U);           // flags
        append_le16(out, 0U);           // method
        append_le16(out, 0U);           // time
        append_le16(out, 0U);           // date
        append_le32(out, record.crc);
        append_le32(out, record.size);
        append_le32(out, record.size);
        append_le16(out, static_cast<std::uint32_t>(record.name.size()));
        append_le16(out, 0U);  // extra
        append_le16(out, 0U);  // comment
        append_le16(out, 0U);  // disk number
        append_le16(out, 0U);  // internal attributes
        append_le32(out, 0U);  // external attributes
        append_le32(out, record.offset);
        out.insert(out.end(), record.name.begin(), record.name.end());
    }
    const auto central_size =
        static_cast<std::uint32_t>(out.size()) - central_offset;
    append_le32(out, 0x06054B50U);  // end of central directory
    append_le16(out, 0U);           // disk number
    append_le16(out, 0U);           // central directory disk
    append_le16(out, static_cast<std::uint32_t>(central.size()));
    append_le16(out, static_cast<std::uint32_t>(central.size()));
    append_le32(out, central_size);
    append_le32(out, central_offset);
    append_le16(out, 0U);  // archive comment length
    return out;
}

}  // namespace qcore::image::test
