// qcore::interchange::formats — readers and writers for XMEML, OTIO,
// FCPXML, EDL CMX 3600, .fcproj, and .prproj (ORDER 64 Stages 9-12).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "qcore/interchange/model.hpp"
#include "qcore/result.hpp"

namespace qcore::interchange {

inline constexpr std::uint32_t kMaxSupportedFcprojVersion = 1;
inline constexpr std::uint32_t kMaxSupportedQdprojVersion = 1;
inline constexpr const char* kQdprojFormatId = "qassimz.qdproj";
// The version this reader was written against. A newer file is parsed for
// everything it states that this reader knows and the rest is recorded, never
// refused; the floor exists because below it the element graph this reader
// walks does not exist.
inline constexpr std::uint32_t kMinSupportedPrprojVersion = 1;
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

// Media availability (owner decision 3: missing media is reported in the
// import_report, never a failed open).
//
// The reader stays pure: it records what the file says and touches no disk.
// This pass adds what the caller can know about the paths, through a resolver
// so it is testable and so a host that maps a project's drives can answer for
// itself.
using media_resolver = std::function<bool(std::string_view path)>;

// Answers from the local filesystem. A Windows path on a POSIX host resolves
// to nothing, which is exactly what the report should say on that machine.
[[nodiscard]] media_resolver local_filesystem_resolver();

// Fills project.report.media with one row per media item and records a
// finding for each item that is missing. Never fails, never throws: an item it
// cannot classify is reported as such rather than dropped.
void report_media_availability(timeline_project& project,
                               const media_resolver& resolver);

// The FourCC a generated-media path packs, when it packs one. Returns nullopt
// for a path that is a real path. The four characters are returned by value
// rather than written through an out-parameter so that this function allocates
// nothing and is genuinely noexcept; a caller that wants a string builds one.
[[nodiscard]] std::optional<std::array<char, 4>> decode_generated_media_path(
    std::string_view path) noexcept;

// The label this reader resolves a generated-media FourCC to, or an empty
// string when it has no name for it. Only the codes seen in a real file are
// named; any other still reports as generated media with its code.
[[nodiscard]] std::string_view generated_media_label(
    std::string_view fourcc) noexcept;

// Stage 12: Premiere Pro .prproj (gzip + CRC-32 + ISIZE check + flat object
// graph XML, read + lossless round-trip edit + fresh write)
[[nodiscard]] qcore::result<timeline_project> read_prproj(
    std::span<const std::uint8_t> gzip_bytes);
[[nodiscard]] qcore::result<std::vector<std::uint8_t>> write_prproj(
    const timeline_project& project);
// The same write, recording what it refused to change and why. A refusal is
// not a failure: the element is written untouched and the file is still valid.
[[nodiscard]] qcore::result<std::vector<std::uint8_t>> write_prproj(
    const timeline_project& project, import_report& report);

}  // namespace qcore::interchange
