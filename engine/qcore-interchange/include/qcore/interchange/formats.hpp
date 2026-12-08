// qcore::interchange::formats — readers and writers for XMEML, OTIO,
// FCPXML, EDL CMX 3600, .fcproj, and .prproj (ORDER 64 Stages 9-12).
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "qcore/interchange/model.hpp"
#include "qcore/result.hpp"

namespace qcore::interchange {

inline constexpr std::uint32_t kMaxSupportedFcprojVersion = 1;
inline constexpr std::uint32_t kMaxSupportedQdprojVersion = 1;
inline constexpr const char* kQdprojFormatId = "qassimz.qdproj";
inline constexpr std::uint32_t kMaxSupportedPrprojVersion = 3;
inline constexpr std::size_t kMaxPrprojUncompressedBytes = 64ULL * 1024ULL * 1024ULL;

// Stage 9 & 10: XMEML (FCP7 XML v4 and v5)
[[nodiscard]] qcore::result<timeline_project> read_xmeml(std::string_view xml);
[[nodiscard]] qcore::result<std::string> write_xmeml(
    const timeline_project& project);

// Stage 10: OpenTimelineIO JSON
[[nodiscard]] qcore::result<timeline_project> read_otio(std::string_view json);
[[nodiscard]] qcore::result<std::string> write_otio(
    const timeline_project& project);

// Stage 10: FCPXML (1.9 to 1.11, read-only)
[[nodiscard]] qcore::result<timeline_project> read_fcpxml(std::string_view xml);

// Stage 10: EDL CMX 3600
[[nodiscard]] qcore::result<timeline_project> read_edl(
    std::string_view text, rational_rate fps = {24, 1});
[[nodiscard]] qcore::result<std::string> write_edl(
    const timeline_project& project);

// Stage 11: FilmCraft .fcproj (UTF-8 JSON, read-only)
[[nodiscard]] qcore::result<timeline_project> read_fcproj(
    std::string_view json);

// Native Qassimz project format (.qdproj, pretty-printed UTF-8 JSON, read + write)
[[nodiscard]] qcore::result<timeline_project> read_qdproj(
    std::string_view json);
[[nodiscard]] qcore::result<std::string> write_qdproj(
    const timeline_project& project);

// Stage 12: Premiere Pro .prproj (gzip + CRC-32 + ISIZE check + flat object
// graph XML, read + lossless round-trip edit + fresh write)
[[nodiscard]] qcore::result<timeline_project> read_prproj(
    std::span<const std::uint8_t> gzip_bytes);
[[nodiscard]] qcore::result<std::vector<std::uint8_t>> write_prproj(
    const timeline_project& project);

}  // namespace qcore::interchange
