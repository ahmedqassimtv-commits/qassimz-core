// qcore::fonts::file_source — a directory on this machine (ORDER 66 3.3).
#include "qcore/fonts/source.hpp"

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "qcore/fonts/errors.hpp"

namespace qcore::fonts {
namespace {

using qcore::error;
using qcore::make_error;
using qcore::result;

[[nodiscard]] error rejected(std::string_view relative_path, std::string_view why) {
  std::string message = "source refused path '";
  message += relative_path;
  message += "': ";
  message += why;
  return make_error(errors::kFontsSourceRejected, std::move(message), errors::kCategory);
}

// A path from the index is always relative and always inside the root. The
// check happens before the filesystem is touched, so "..", an absolute path
// and a Windows drive letter are refused rather than resolved. Both separators
// count, because on Windows a backslash separates: "..\..\Windows\win.ini"
// is a traversal there even though this build would open it as one file name.
[[nodiscard]] bool is_safe_relative(std::string_view relative_path) {
  if (relative_path.empty()) return false;
  if (relative_path.front() == '/' || relative_path.front() == '\\') return false;
  if (relative_path.find('\0') != std::string_view::npos) return false;
  if (relative_path.size() > 1 && relative_path[1] == ':') return false;
  std::size_t start = 0;
  while (start <= relative_path.size()) {
    const std::size_t end = relative_path.find_first_of("/\\", start);
    const std::string_view part = relative_path.substr(start, end == std::string_view::npos ? std::string_view::npos
                                                                                           : end - start);
    if (part == "..") return false;
    if (end == std::string_view::npos) break;
    start = end + 1;
  }
  return true;
}

}  // namespace

result<file_source> file_source::open(const std::filesystem::path& root) {
  std::error_code ec;
  std::filesystem::path normalised = std::filesystem::weakly_canonical(root, ec);
  if (ec) {
    return result<file_source>::err(make_error(errors::kFontsSourceFailed,
                                               "cannot resolve source root: " + ec.message(), errors::kCategory));
  }
  if (!std::filesystem::is_directory(normalised, ec) || ec) {
    return result<file_source>::err(make_error(errors::kFontsSourceFailed,
                                               "source root is not a directory: " + normalised.string(),
                                               errors::kCategory));
  }
  return result<file_source>::ok(file_source(std::move(normalised)));
}

result<void> file_source::fetch(std::string_view relative_path, const std::filesystem::path& sink) {
  if (!is_safe_relative(relative_path)) return result<void>::err(rejected(relative_path, "not a relative path inside the root"));

  const std::filesystem::path from = root_ / std::filesystem::path(std::string(relative_path));
  std::error_code ec;
  if (!std::filesystem::is_regular_file(from, ec) || ec) {
    return result<void>::err(make_error(errors::kFontsFileMissing,
                                        "no such file at the source: " + std::string(relative_path),
                                        errors::kCategory));
  }

  std::ifstream input(from, std::ios::binary);
  if (!input) {
    return result<void>::err(make_error(errors::kFontsSourceFailed,
                                        "cannot open source file: " + from.string(), errors::kCategory));
  }

  std::error_code parent_ec;
  std::filesystem::create_directories(sink.parent_path(), parent_ec);
  std::ofstream output(sink, std::ios::binary | std::ios::trunc);
  if (!output) {
    return result<void>::err(make_error(errors::kFontsSourceFailed,
                                        "cannot open sink: " + sink.string(), errors::kCategory));
  }

  // On the heap, not the stack: a 64 KiB frame tripped MSVC's C6262 gate.
  std::vector<char> buffer(std::size_t{64} * 1024);
  while (input.good()) {
    input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const std::streamsize got = input.gcount();
    if (got > 0) {
      output.write(buffer.data(), got);
      if (!output) {
        return result<void>::err(make_error(errors::kFontsSourceFailed,
                                            "write failed: " + sink.string(), errors::kCategory));
      }
    }
  }
  if (!input.eof()) {
    return result<void>::err(make_error(errors::kFontsSourceFailed,
                                        "read failed: " + from.string(), errors::kCategory));
  }
  return result<void>::ok();
}

}  // namespace qcore::fonts
