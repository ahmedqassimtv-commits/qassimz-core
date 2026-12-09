// apps/fontdraft/src/ui_staging.cpp — the portable half of serving the panel
// from the app's own data folder. See ui_staging.hpp for why.
#include "ui_staging.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <span>
#include <system_error>
#include <utility>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "qcore/security/crypto.hpp"

namespace qassimz::fontdraft {
namespace {

namespace fs = std::filesystem;

// The error category for everything this file reports. The app turns these
// into the dialog and the log line, so the category is part of the text the
// user ends up reading.
constexpr std::string_view kCategory = "fontdraft.ui";

// A panel asset is a page, a script or a stylesheet. The largest thing in the
// panel is a few kilobytes; the cap only exists so a surprise file cannot be
// read whole into memory.
constexpr std::uintmax_t kMaxAssetBytes = 4ULL * 1024ULL * 1024ULL;

qcore::error ui_error(int code, std::string message) {
  return qcore::make_error(code, std::move(message), std::string(kCategory));
}

bool has_non_ascii(const std::string& text) {
  return std::any_of(text.begin(), text.end(), [](char unit) {
    return static_cast<unsigned char>(unit) >= 0x80;
  });
}

// A reparse point is a junction, a symlink, or a cloud placeholder: the one
// attribute that makes a path stop behaving like a plain folder. Windows
// reports it as a file attribute; on POSIX the equivalent is a symlink, which
// is what the Linux tests exercise.
bool is_reparse_point(const fs::path& path) {
#if defined(_WIN32)
  const DWORD attributes = ::GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES &&
         (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
  std::error_code ec;
  const fs::file_status status = fs::symlink_status(path, ec);
  return !ec && fs::is_symlink(status);
#endif
}

std::string hex_digest(const qcore::security::sha256_digest& digest) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(digest.size() * 2);
  for (const std::uint8_t byte : digest) {
    out.push_back(kHex[byte >> 4]);
    out.push_back(kHex[byte & 0x0F]);
  }
  return out;
}

qcore::result<std::vector<std::uint8_t>> read_whole_file(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  if (!in) {
    return qcore::result<std::vector<std::uint8_t>>::err(
        ui_error(qcore::errors::kIoError, "cannot open " + path_to_utf8(file)));
  }
  std::vector<std::uint8_t> bytes;
  char buffer[8192];
  while (in.read(buffer, static_cast<std::streamsize>(sizeof(buffer))) ||
         in.gcount() > 0) {
    const std::streamsize got = in.gcount();
    bytes.insert(bytes.end(),
                 reinterpret_cast<const std::uint8_t*>(buffer),
                 reinterpret_cast<const std::uint8_t*>(buffer) + got);
    if (bytes.size() > kMaxAssetBytes) {
      return qcore::result<std::vector<std::uint8_t>>::err(ui_error(
          qcore::errors::kUnsupported,
          "ui asset is larger than 4 MiB: " + path_to_utf8(file)));
    }
  }
  if (in.bad()) {
    return qcore::result<std::vector<std::uint8_t>>::err(
        ui_error(qcore::errors::kIoError, "cannot read " + path_to_utf8(file)));
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(bytes));
}

qcore::result<void> write_whole_file(const fs::path& file,
                                    std::span<const std::uint8_t> bytes) {
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  if (!out) {
    return qcore::result<void>::err(
        ui_error(qcore::errors::kIoError, "cannot write " + path_to_utf8(file)));
  }
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
  out.flush();
  if (!out) {
    return qcore::result<void>::err(
        ui_error(qcore::errors::kIoError, "cannot write " + path_to_utf8(file)));
  }
  return qcore::result<void>::ok();
}

}  // namespace

std::string path_to_utf8(const fs::path& value) {
#if defined(_WIN32)
  const std::wstring& wide = value.native();
  if (wide.empty()) {
    return {};
  }
  const int needed = ::WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                           static_cast<int>(wide.size()),
                                           nullptr, 0, nullptr, nullptr);
  if (needed <= 0) {
    return "<unrepresentable path>";
  }
  std::string out(static_cast<std::size_t>(needed), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                        out.data(), needed, nullptr, nullptr);
  return out;
#else
  return value.string();
#endif
}

std::string_view to_string(ui_path_kind kind) {
  switch (kind) {
    case ui_path_kind::missing:
      return "missing";
    case ui_path_kind::local_ascii:
      return "local-ascii";
    case ui_path_kind::local_non_ascii:
      return "local-non-ascii";
    case ui_path_kind::unc:
      return "unc";
    case ui_path_kind::reparse_point:
      return "reparse-point";
  }
  return "unknown";
}

ui_path_report classify_ui_path(const fs::path& folder) {
  ui_path_report report;
  std::error_code ec;
  if (folder.empty() || !fs::is_directory(folder, ec) || ec) {
    report.kind = ui_path_kind::missing;
    return report;
  }

  // A UNC root is neither ASCII-local nor an ordinary reparse point, and the
  // verdict has to name it: a browser process reading a share is a different
  // failure from a browser process reading a local folder.
  const std::string root = path_to_utf8(folder.root_name());
  report.is_unc = root.rfind("\\\\", 0) == 0 || root.rfind("//", 0) == 0;

  for (const fs::path& component : folder) {
    const std::string text = path_to_utf8(component);
    if (has_non_ascii(text)) {
      report.has_non_ascii = true;
      if (report.non_ascii_component.empty()) {
        report.non_ascii_component = text;
      }
    }
  }

  // The folder and its ancestors: a junction or a cloud placeholder halfway
  // down the path breaks a read as surely as one at the end, and the deepest
  // one is the one that matters. A drive root has no parent of its own, so
  // the walk stops there rather than looping.
  fs::path probe = folder;
  while (!probe.empty()) {
    if (is_reparse_point(probe)) {
      report.is_reparse = true;
      report.reparse_component = path_to_utf8(probe.filename().empty()
                                                  ? probe
                                                  : probe.filename());
      break;
    }
    const fs::path parent = probe.parent_path();
    if (parent == probe) {
      break;
    }
    probe = parent;
  }

  if (report.is_unc) {
    report.kind = ui_path_kind::unc;
  } else if (report.is_reparse) {
    report.kind = ui_path_kind::reparse_point;
  } else if (report.has_non_ascii) {
    report.kind = ui_path_kind::local_non_ascii;
  } else {
    report.kind = ui_path_kind::local_ascii;
  }
  return report;
}

std::string ui_path_verdict(const ui_path_report& report) {
  if (report.kind == ui_path_kind::missing) {
    return "missing";
  }
  std::string verdict;
  const auto append = [&verdict](std::string_view token,
                                 const std::string& detail) {
    if (!verdict.empty()) {
      verdict += "; ";
    }
    verdict += token;
    if (!detail.empty()) {
      verdict += ": ";
      verdict += detail;
    }
  };
  if (report.is_unc) {
    append("unc", {});
  }
  if (report.has_non_ascii) {
    append("non-ascii", report.non_ascii_component);
  }
  if (report.is_reparse) {
    append("reparse", report.reparse_component);
  }
  if (verdict.empty()) {
    return "ascii-local";
  }
  return verdict;
}

qcore::result<staged_ui> stage_ui_assets(const fs::path& source,
                                         const fs::path& destination) {
  std::error_code ec;
  if (source.empty() || !fs::is_directory(source, ec) || ec) {
    return qcore::result<staged_ui>::err(ui_error(
        qcore::errors::kNotFound,
        "ui source folder is not a directory: " + path_to_utf8(source)));
  }
  if (destination.empty()) {
    return qcore::result<staged_ui>::err(ui_error(
        qcore::errors::kInvalidArgument, "ui destination folder is empty"));
  }
  fs::create_directories(destination, ec);
  if (ec) {
    return qcore::result<staged_ui>::err(ui_error(
        qcore::errors::kIoError,
        "cannot create the ui destination: " + path_to_utf8(destination) +
            " (" + ec.message() + ")"));
  }

  // Relative paths first, sorted: the copy order is deterministic and the
  // stale-file prune at the end works from one set.
  std::vector<fs::path> relatives;
  try {
    for (const fs::directory_entry& entry : fs::recursive_directory_iterator(
             source, fs::directory_options::skip_permission_denied)) {
      if (!entry.is_regular_file()) {
        continue;
      }
      relatives.push_back(entry.path().lexically_relative(source));
    }
  } catch (const fs::filesystem_error& failure) {
    return qcore::result<staged_ui>::err(ui_error(
        qcore::errors::kIoError,
        "cannot list the ui source: " + std::string(failure.what())));
  }
  std::sort(relatives.begin(), relatives.end());
  if (relatives.empty()) {
    return qcore::result<staged_ui>::err(ui_error(
        qcore::errors::kNotFound,
        "ui source folder is empty: " + path_to_utf8(source)));
  }

  staged_ui staged;
  for (const fs::path& relative : relatives) {
    const fs::path from = source / relative;
    const fs::path to = destination / relative;
    const auto bytes = read_whole_file(from);
    if (!bytes.has_value()) {
      return qcore::result<staged_ui>::err(bytes.error());
    }
    const auto digest = qcore::security::sha256(bytes.value());
    if (!digest.has_value()) {
      return qcore::result<staged_ui>::err(ui_error(
          qcore::errors::kIoError,
          "cannot hash " + path_to_utf8(from) + ": " +
              digest.error().to_string()));
    }
    if (to.has_parent_path()) {
      fs::create_directories(to.parent_path(), ec);
      if (ec) {
        return qcore::result<staged_ui>::err(ui_error(
            qcore::errors::kIoError,
            "cannot create " + path_to_utf8(to.parent_path()) + " (" +
                ec.message() + ")"));
      }
    }
    fs::path temporary = to;
    temporary += ".staging";
    if (const qcore::result<void> written =
            write_whole_file(temporary, bytes.value());
        !written.has_value()) {
      return qcore::result<staged_ui>::err(written.error());
    }
    // Read the copy back and hash what actually reached the disk: a copy that
    // reported success but wrote nothing is exactly the failure this exists
    // to catch, and the source bytes are already in hand to compare against.
    const auto written_bytes = read_whole_file(temporary);
    if (!written_bytes.has_value()) {
      return qcore::result<staged_ui>::err(written_bytes.error());
    }
    const auto written_digest = qcore::security::sha256(written_bytes.value());
    if (!written_digest.has_value()) {
      return qcore::result<staged_ui>::err(ui_error(
          qcore::errors::kIoError,
          "cannot hash the copy of " + path_to_utf8(relative) + ": " +
              written_digest.error().to_string()));
    }
    if (written_digest.value() != digest.value() ||
        written_bytes.value().size() != bytes.value().size()) {
      return qcore::result<staged_ui>::err(ui_error(
          qcore::errors::kIoError,
          "ui asset copy verification failed: " + path_to_utf8(relative) +
              " source " + std::to_string(bytes.value().size()) + " bytes sha256 " +
              hex_digest(digest.value()) + ", copy " +
              std::to_string(written_bytes.value().size()) + " bytes sha256 " +
              hex_digest(written_digest.value())));
    }
    // std::filesystem::rename will not replace an existing file on Windows, so
    // the target is removed first; the temporary name means the virtual host
    // never sees a half-written page either way.
    fs::remove(to, ec);
    fs::rename(temporary, to, ec);
    if (ec) {
      return qcore::result<staged_ui>::err(ui_error(
          qcore::errors::kIoError,
          "cannot move the ui copy into place: " + path_to_utf8(to) + " (" +
              ec.message() + ")"));
    }
    ++staged.files;
    staged.bytes += bytes.value().size();
  }

  // A page this build no longer ships must not survive in the served folder:
  // the virtual host serves whatever is there, so a stale fallback page would
  // be served as if it were current. The error_code overloads are used
  // throughout: pruning is housekeeping, and a folder that cannot be listed
  // must not fail a start that otherwise has a complete, verified copy (the
  // readability check above is what decides whether the panel is usable).
  std::error_code prune_error;
  std::vector<fs::path> stale;
  for (fs::recursive_directory_iterator entry(
           destination, fs::directory_options::skip_permission_denied,
           prune_error),
       end;
       !prune_error && entry != end; entry.increment(prune_error)) {
    std::error_code entry_error;
    if (!entry->is_regular_file(entry_error) || entry_error) {
      continue;
    }
    const fs::path relative = entry->path().lexically_relative(destination);
    if (std::find(relatives.begin(), relatives.end(), relative) ==
        relatives.end()) {
      stale.push_back(entry->path());
    }
  }
  for (const fs::path& file : stale) {
    fs::remove(file, ec);
  }

  return qcore::result<staged_ui>::ok(staged);
}

qcore::result<void> verify_ui_assets_readable(
    const std::filesystem::path& folder,
    const std::vector<std::string>& required) {
  for (const std::string& name : required) {
    const fs::path file = folder / fs::path(name);
    std::error_code ec;
    if (!fs::is_regular_file(file, ec) || ec) {
      return qcore::result<void>::err(ui_error(
          qcore::errors::kNotFound,
          "staged ui asset is missing: " + path_to_utf8(file)));
    }
    const auto bytes = read_whole_file(file);
    if (!bytes.has_value()) {
      return qcore::result<void>::err(bytes.error());
    }
    if (bytes.value().empty()) {
      return qcore::result<void>::err(ui_error(
          qcore::errors::kIoError,
          "staged ui asset is empty: " + path_to_utf8(file)));
    }
  }
  return qcore::result<void>::ok();
}

const std::vector<std::string>& required_ui_assets() {
  static const std::vector<std::string> kRequired{"index.html", "fallback.html",
                                                 "app.css", "app.js"};
  return kRequired;
}

}  // namespace qassimz::fontdraft
