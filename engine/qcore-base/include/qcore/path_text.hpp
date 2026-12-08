// Path-to-text conversion for messages (defect sweep BASE-03/DIAG-02).
//
// std::filesystem::path::string() converts through the ANSI code
// page on Windows and THROWS std::system_error when the path holds
// characters the code page cannot represent (e.g. an Arabic folder
// name) — exactly when the path is being put into an error message.
// path_to_utf8 goes through u8string() instead: UTF-8 is always
// representable, so the conversion never fails on path content.
#pragma once

#include <filesystem>
#include <string>
#include <string_view>

namespace qcore {

inline std::string path_to_utf8(const std::filesystem::path& path) {
  const std::u8string utf8 = path.u8string();
  return std::string(reinterpret_cast<const char*>(utf8.data()),
                     utf8.size());
}

// The one absolute-path rule for the whole tree. Before this lived here,
// three different answers existed for the same text: qcore-host's
// activation check (this rule), qcore-security's path containment
// (std::filesystem::path::is_absolute) and the worker's document path
// check (std::filesystem::path::is_absolute as well). Those two disagree
// with each other across platforms -- "/x" is not absolute on Windows and
// "C:/x" is not absolute on POSIX -- so the same request could be
// accepted by one layer and refused by another.
//
// True when `path` is absolute under either platform's rules: POSIX
// (starts with '/'), a Windows drive-letter path ("C:\\..." or
// "C:/..."), or a UNC path ("\\\\server\\share\\..."). The check is pure over the
// UTF-8 text, so every form is testable on every platform. A
// drive-relative path ("C:foo"), a rooted-but-driveless path ("\\foo")
// and the empty string are not absolute.
[[nodiscard]] inline bool is_absolute_path_utf8(std::string_view path) noexcept {
  if (path.empty()) {
    return false;
  }
  if (path.front() == '/') {
    return true;
  }
  const char drive = path[0];
  const bool is_drive_letter =
      (drive >= 'A' && drive <= 'Z') || (drive >= 'a' && drive <= 'z');
  if (path.size() >= 3 && is_drive_letter && path[1] == ':' &&
      (path[2] == '\\' || path[2] == '/')) {
    return true;
  }
  if (path.size() > 4 && path[0] == '\\' && path[1] == '\\' &&
      path[2] != '\\') {
    return path.find('\\', 2) != std::string_view::npos;
  }
  return false;
}

// Constructs a native std::filesystem::path from UTF-8 text without going
// through the process ANSI code page on Windows (A-35).
inline std::filesystem::path path_from_utf8(std::string_view utf8) {
  std::u8string u8;
  u8.reserve(utf8.size());
  for (const char ch : utf8) {
    u8.push_back(static_cast<char8_t>(static_cast<unsigned char>(ch)));
  }
  return std::filesystem::path(u8);
}

}  // namespace qcore
