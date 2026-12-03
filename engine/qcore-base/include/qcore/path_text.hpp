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

namespace qcore {

inline std::string path_to_utf8(const std::filesystem::path& path) {
  const std::u8string utf8 = path.u8string();
  return std::string(reinterpret_cast<const char*>(utf8.data()),
                     utf8.size());
}

}  // namespace qcore
