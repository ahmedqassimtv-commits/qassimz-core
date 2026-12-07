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
