// apps/qassimz-host — host data-path resolution (APP-04/APP-05,
// defect sweep Commit 10).
//
// Pure path logic, separated from wWinMain so it is unit-testable:
// the host's data directory is %LOCALAPPDATA%\QASSIMZ.Host and
// NOTHING else. There is no executable-directory fallback (the old
// code silently put crash dumps beside the exe when LOCALAPPDATA
// was unavailable — a directory that may be read-only or shared);
// an unresolvable root or an over-long path is an explicit
// startup failure with a clear message.
//
// D-15: the root is resolved ONCE through
// SHGetKnownFolderPath(FOLDERID_LocalAppData) — never from the
// LOCALAPPDATA environment variable, which the launching process
// controls and could redirect storage away from the profile root.
// Every consumer (data directory, crash dumps, storage root,
// window state, WebView2 user-data folder) derives from that one
// resolved root.
#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>

#ifdef _WIN32
#include <ShlObj.h>
#include <windows.h>
#endif

#include "qcore/error.hpp"
#include "qcore/result.hpp"

namespace qassimz::host_app {

// Upper bound for the dump directory path: dump file names append
// "<prefix>-<timestamp>-<pid>.dmp" plus a ".json" sibling, so the
// directory itself must leave headroom under the classic MAX_PATH
// budget for consumers that still use non-long-path APIs.
inline constexpr std::size_t kMaxDumpDirectoryPathChars = 240;

#ifdef _WIN32
// The one root resolution: the profile's LocalAppData known
// folder. The environment is never consulted.
inline qcore::result<std::filesystem::path> known_local_app_data() {
  PWSTR folder = nullptr;
  const HRESULT hr = SHGetKnownFolderPath(FOLDERID_LocalAppData, 0,
                                          nullptr, &folder);
  if (FAILED(hr) || folder == nullptr) {
    if (folder != nullptr) {
      ::CoTaskMemFree(folder);
    }
    return qcore::result<std::filesystem::path>::err(qcore::make_error(
        qcore::errors::kNotFound,
        "SHGetKnownFolderPath(FOLDERID_LocalAppData) failed; QASSIMZ "
        "Host cannot choose a data directory",
        "qassimz.host"));
  }
  const std::filesystem::path root(folder);
  ::CoTaskMemFree(folder);
  return qcore::result<std::filesystem::path>::ok(root);
}
#endif

inline qcore::result<std::filesystem::path> resolve_data_directory(
    const std::optional<std::filesystem::path>& local_app_data) {
  if (!local_app_data.has_value() || local_app_data->empty()) {
    return qcore::result<std::filesystem::path>::err(qcore::make_error(
        qcore::errors::kNotFound,
        "the local app-data root could not be resolved; QASSIMZ Host "
        "cannot choose a data directory",
        "qassimz.host"));
  }
  return qcore::result<std::filesystem::path>::ok(*local_app_data /
                                                  "QASSIMZ.Host");
}

inline qcore::result<std::filesystem::path> resolve_dump_directory(
    const std::optional<std::filesystem::path>& local_app_data) {
  auto data = resolve_data_directory(local_app_data);
  if (!data.has_value()) {
    return data;
  }
  std::filesystem::path dump = data.value() / "crashes";
  if (dump.native().size() > kMaxDumpDirectoryPathChars) {
    return qcore::result<std::filesystem::path>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "crash dump directory path is too long (" +
            std::to_string(dump.native().size()) + " chars, max " +
            std::to_string(kMaxDumpDirectoryPathChars) + ")",
        "qassimz.host"));
  }
  return qcore::result<std::filesystem::path>::ok(std::move(dump));
}

// APP-05: the single-instance lock file inside the data directory.
inline std::filesystem::path instance_lock_file(
    const std::filesystem::path& data_directory) {
  return data_directory / "instance.lock";
}

}  // namespace qassimz::host_app
