// apps/qassimz-host — per-user .qdt file association, qassimz:// protocol
// registration, and uninstall manifest (ORDER 54, Stage 1, PR 4 — rules 37,
// 43, 45).
//
// Per-user registry writes ONLY under HKCU\Software\Classes (no HKLM, no
// elevation). Never fights for the default handler if another app already
// owns .qdt. Every created key is recorded in the uninstall manifest as it
// is created, and uninstall removes exactly those keys and nothing else.
#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/result.hpp"

namespace qassimz::host_app {

// Formats `"<exe_path>" "%1"` so the shell passes a file path (including
// spaces or non-ASCII / Arabic characters) or a qassimz:// URL as one
// quoted argument.
[[nodiscard]] std::string format_association_command_utf8(
    std::string_view executable_path_utf8);

struct uninstall_manifest {
  // Exact HKCU-relative subkey paths created by register_per_user_associations,
  // in creation order (uninstallation deletes them in reverse order).
  std::vector<std::string> created_keys;

  friend bool operator==(const uninstall_manifest&,
                         const uninstall_manifest&) = default;
};

[[nodiscard]] qcore::result<void> write_uninstall_manifest(
    const std::filesystem::path& manifest_path,
    const uninstall_manifest& manifest);

[[nodiscard]] qcore::result<uninstall_manifest> read_uninstall_manifest(
    const std::filesystem::path& manifest_path);

#ifdef _WIN32
struct association_options {
  // HKCU-relative root under which keys are created. Production uses
  // "Software\\Classes". Win32 tests pass a test-only subkey under
  // "Software\\Classes\\..." so nothing outside the test subkey is touched.
  std::string classes_root_subkey = "Software\\Classes";
  std::filesystem::path executable_path;
  std::filesystem::path manifest_path;
};

// Registers .qdt (OpenWithProgids only — never steals an existing default
// handler) and the qassimz:// protocol under HKCU\<classes_root_subkey>,
// recording every newly created key into the uninstall manifest as it is
// created and writing the manifest atomically.
[[nodiscard]] qcore::result<uninstall_manifest> register_per_user_associations(
    const association_options& options);

// Removes exactly the HKCU keys recorded in `manifest_path` (in reverse
// creation order) and nothing else.
[[nodiscard]] qcore::result<void> unregister_per_user_associations(
    const std::filesystem::path& manifest_path);
#endif

}  // namespace qassimz::host_app
