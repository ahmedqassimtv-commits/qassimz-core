// apps/qassimz-host — qassimz:// protocol URL parser and session open policy
// (ORDER 54, Stage 1, PR 4 — rules 38 to 42).
//
// Pure portable C++: no Win32, no registry, no file I/O, so every rule is
// directly unit-testable on Linux and Windows.
//
// Exact grammar:
//   qassimz://open?type=<doc_type>&path=<percent-encoded absolute local path>
// (parameters may appear in either order; `type` is optional; `path` is
// required; each parameter at most once; no other parameter, no fragment,
// total URL length <= 2048 characters).
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/result.hpp"

namespace qassimz::host_app {

inline constexpr std::size_t kMaxProtocolUrlChars = 2048;
inline constexpr std::size_t kMaxProtocolDocTypeChars = 96;
inline constexpr std::size_t kMinProtocolDocTypeSegments = 3;
inline constexpr std::size_t kMaxProtocolDocTypeSegments = 6;

struct parsed_protocol_url {
  std::string action;    // always "open"
  std::string doc_type;  // empty when omitted; validated reverse-DNS when set
  std::string path;      // percent-decoded UTF-8 absolute local path

  friend bool operator==(const parsed_protocol_url&,
                         const parsed_protocol_url&) = default;
};

// Reverse-DNS doc-type grammar (ORDER 54 rule 69 / PR 4 rule 42):
// lowercase ASCII letters, digits, and dots; 3 to 6 non-empty segments;
// total length at most 96 characters (e.g. "qassimz.hub.workspace").
[[nodiscard]] bool is_valid_protocol_doc_type(
    std::string_view doc_type) noexcept;

// True when `arg` begins with the "qassimz://" scheme prefix.
[[nodiscard]] bool is_protocol_url(std::string_view arg) noexcept;

// Parses and validates a qassimz:// URL, failing at the first violation with
// a named error. Never interprets commands, scripts, URLs to fetch, or any
// parameter other than `type` and `path`.
[[nodiscard]] qcore::result<parsed_protocol_url> parse_protocol_url(
    std::string_view url);

// Session-scoped confirmation policy for protocol-originated opens
// (ORDER 54 rule 65 / PR 4 rule 41):
//   - Paths inside a known document root are allowed silently.
//   - Any other path requires a one-time user confirmation showing the full
//     path; the answer is remembered for that path for the session.
class protocol_open_policy {
 public:
  enum class decision : std::uint8_t { allow, deny };

  explicit protocol_open_policy(
      std::vector<std::filesystem::path> known_roots = {});

  [[nodiscard]] bool is_in_known_root(
      const std::filesystem::path& path) const;
  [[nodiscard]] std::optional<decision> remembered(
      std::string_view path) const;
  void remember(std::string path, decision choice);

 private:
  std::vector<std::filesystem::path> known_roots_;
  std::map<std::string, decision, std::less<>> session_decisions_;
};

}  // namespace qassimz::host_app
