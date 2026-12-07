// apps/qassimz-host — command-line parsing and safe read-only document open
// (ORDER 54, Stage 1C).
//
// Accepts at most one document path from the command line:
//   - "--open" <absolute local path>
//   - <absolute local path>
// Everything else (no arguments, unknown flags, extra arguments) is ignored
// and never treated as a path. A candidate path that is empty, relative,
// longer than 4096 characters, a device path, a UNC path, or contains a
// control character is rejected with a named error (kActivationBadPath).
#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>

#include "qcore/result.hpp"
#ifdef _WIN32
#include "qcore/security/process_hardening.hpp"
#endif

namespace qassimz::host_app {

// Stage 1C rule 44: maximum accepted command-line document path length.
inline constexpr std::size_t kMaxCommandLinePathChars = 4096;

struct launch_request {
  std::string path;
  std::string doc_type;
  std::string origin;  // "shell" or "protocol"

  friend bool operator==(const launch_request&,
                         const launch_request&) = default;
};

// Pure portable parser over argument tokens (excluding argv[0]).
// Returns:
//   - ok(std::nullopt) when no document was requested or the arguments
//     are in an ignored form;
//   - ok(utf8_path) when a valid absolute local document path was given;
//   - err(kActivationBadPath) when a candidate path fails Stage 1C rules.
[[nodiscard]] qcore::result<std::optional<std::string>>
parse_command_line_args(std::span<const std::string_view> args);

// Parses either a qassimz:// protocol URL (origin "protocol") or a file path
// (--open <path> / <path>, origin "shell").
[[nodiscard]] qcore::result<std::optional<launch_request>> parse_launch_args(
    std::span<const std::string_view> args);

#ifdef _WIN32
// Parses wWinMain's command_line parameter (which excludes the executable
// name) with ::CommandLineToArgvW, converts arguments via qcore::path_to_utf8,
// and validates through parse_command_line_args().
[[nodiscard]] qcore::result<std::optional<std::string>>
parse_command_line_win32(const wchar_t* command_line);

// Parses wWinMain's command_line parameter for either a qassimz:// URL
// (origin "protocol") or a shell document path (origin "shell").
[[nodiscard]] qcore::result<std::optional<launch_request>> parse_launch_win32(
    const wchar_t* command_line);

// Opens `path` read-only with reparse points rejected through the existing
// qcore::security::open_file_no_reparse() helper (Stage 1C rule 45).
[[nodiscard]] qcore::result<qcore::security::unique_file_handle>
open_document_readonly_no_reparse(const std::filesystem::path& path);
#endif

}  // namespace qassimz::host_app
