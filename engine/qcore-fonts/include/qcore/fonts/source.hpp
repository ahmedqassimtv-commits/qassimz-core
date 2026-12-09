// qcore::fonts::source — where index and font bytes come from (ORDER 66
// section 3.3). The library never knows which implementation it holds.
//
// v1 ships file_source only. There is no HTTP client in the engine and
// ORDER 66 keeps it that way: the host fetches the index over https from
// files.qassimz.com, writes it into the app cache, and hands qcore-fonts a
// path through file_source. http_source arrives with qcore-net (ORDER 67)
// and changes nothing above this interface.
#pragma once

#include <filesystem>
#include <string_view>

#include "qcore/result.hpp"

namespace qcore::fonts {

class source {
 public:
  source() = default;
  source(const source&) = delete;
  source& operator=(const source&) = delete;
  source(source&&) = default;
  source& operator=(source&&) = default;
  virtual ~source() = default;

  // Copies the bytes named by `relative_path` (a path from the index, always
  // relative) into `sink`, replacing whatever was there. The sink is a file
  // inside the store or a temporary the caller owns; the source never decides
  // where data lives.
  virtual qcore::result<void> fetch(std::string_view relative_path,
                                    const std::filesystem::path& sink) = 0;
};

// A directory on this machine: the published tree, a mounted copy of it, or
// the cache file the host wrote after downloading the index.
class file_source final : public source {
 public:
  // `root` must be an existing directory. It is normalised once here so a
  // later path cannot escape it.
  static qcore::result<file_source> open(const std::filesystem::path& root);

  qcore::result<void> fetch(std::string_view relative_path,
                            const std::filesystem::path& sink) override;

  [[nodiscard]] const std::filesystem::path& root() const { return root_; }

 private:
  explicit file_source(std::filesystem::path root) : root_(std::move(root)) {}

 public:
  file_source(const file_source&) = delete;
  file_source& operator=(const file_source&) = delete;
  file_source(file_source&&) = default;
  file_source& operator=(file_source&&) = default;
  ~file_source() override = default;

 private:

  std::filesystem::path root_;
};

}  // namespace qcore::fonts
