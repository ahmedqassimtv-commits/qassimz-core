// qcore::security::process_hardening — DLL search-order hardening, protected
// per-user directory DACLs, reparse-safe file opening, and handle-based
// canonical path containment (Phase 05 PR 1).
//
// Pure C++20 public header: no <windows.h>, no DWORD/HANDLE, no vendor types.
// Win32 implementations live in src/process_hardening_win32.cpp; non-Windows
// builds compile src/process_hardening_stub.cpp (returning kUnsupported).
#pragma once

#include <cstdint>
#include <filesystem>

#include "qcore/result.hpp"

namespace qcore::security {

// Controls which directories SetDefaultDllDirectories permits for subsequent
// dynamic DLL loads. Shipped executables pair this with /DEPENDENTLOADFLAG at
// link time so OS import resolution is restricted before entry.
enum class dll_search_scope : std::uint8_t {
  // LOAD_LIBRARY_SEARCH_SYSTEM32 only — used by executables with no
  // side-by-side DLLs (qassimz-ipc-worker, qcore-crash-test).
  system32_only = 0,
  // LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_APPLICATION_DIR — used
  // by qassimz-host, which ships WebView2Loader.dll beside qassimz-host.exe.
  // Installer requirement: the application directory must not be user-writable.
  system32_and_application_dir = 1,
};

// Idempotently hardens the process DLL search order: removes the current
// working directory via SetDllDirectoryW(L"") and restricts default search
// directories via SetDefaultDllDirectories. Intended as the first statement of
// every shipped executable entry point (wWinMain / wmain / main).
qcore::result<void> harden_dll_loading(
    dll_search_scope scope = dll_search_scope::system32_only);

// Creates `directory` (including missing parents) if absent and applies a
// protected DACL granting FILE_ALL_ACCESS (with OBJECT_INHERIT_ACE |
// CONTAINER_INHERIT_ACE) exclusively to {current user SID, NT AUTHORITY\SYSTEM
// (S-1-5-18), BUILTIN\Administrators (S-1-5-32-544)} via handle-based
// SetSecurityInfo. Rejects reparse points (junctions/symlinks) with
// kSecurityReparsePointRejected.
//
// Ownership contract: `directory` MUST be an application-owned data directory
// (never a shared system directory). Any existing DACL on `directory` is
// intentionally replaced in full (not merged) so attacker-planted or inherited
// permissive ACEs (e.g. Everyone/Users) are deterministically revoked.
qcore::result<void> secure_data_directory(
    const std::filesystem::path& directory);

enum class file_access : std::uint8_t {
  read = 0,
  write = 1,
  read_write = 2,
};

enum class file_share : std::uint8_t {
  none = 0,
  read = 1,
  read_write = 2,
};

struct open_file_options {
  file_access access = file_access::read;
  file_share share = file_share::read;
};

// Move-only RAII owner for an opaque OS file handle (Windows HANDLE in src/).
// Empty state is represented canonically by nullptr.
class unique_file_handle {
 public:
  unique_file_handle() noexcept = default;
  explicit unique_file_handle(void* native_handle) noexcept;
  ~unique_file_handle() noexcept;

  unique_file_handle(const unique_file_handle&) = delete;
  unique_file_handle& operator=(const unique_file_handle&) = delete;

  unique_file_handle(unique_file_handle&& other) noexcept;
  unique_file_handle& operator=(unique_file_handle&& other) noexcept;

  void* native_handle() const noexcept { return handle_; }
  explicit operator bool() const noexcept { return handle_ != nullptr; }

  void* release() noexcept;
  void reset(void* native_handle = nullptr) noexcept;

 private:
  void* handle_ = nullptr;
};

// Opens an existing regular file with FILE_FLAG_OPEN_REPARSE_POINT and rejects
// any reparse point (file symlink, directory symlink, or NTFS junction) with
// kSecurityReparsePointRejected. Rejects regular directories with
// kInvalidArgument.
qcore::result<unique_file_handle> open_file_no_reparse(
    const std::filesystem::path& path, open_file_options options = {});

// Resolves the canonical final path of an already-open handle via
// GetFinalPathNameByHandleW (defeats 8.3 short names, alternate volume paths,
// and parent-directory junctions).
qcore::result<std::filesystem::path> final_path_of_handle(
    const unique_file_handle& handle);

// Named input struct for is_path_within (avoids swappable path parameters).
struct path_containment_query {
  std::filesystem::path root;
  std::filesystem::path candidate;
};

// Component-wise canonical containment check. Both paths must be absolute and
// contain no `..` traversal components; Win32 extended prefixes (`\\?\`,
// `\\?\UNC\`) are normalized before comparison. Both paths must use the same
// volume addressing form (e.g. VOLUME_NAME_DOS drive letters from
// final_path_of_handle; `\\?\Volume{GUID}\` is not equated with a drive
// letter). On Windows, component comparison is case-insensitive ordinal (NTFS
// semantics); on POSIX it is exact. Rejects sibling-prefix tricks (e.g.
// `root2` vs `root`).
bool is_path_within(const path_containment_query& query);

// Handle-based containment check: opens `root` without following reparse
// points, resolves canonical final paths for both `root` and `handle` via
// GetFinalPathNameByHandleW, and evaluates is_path_within on the final paths.
qcore::result<bool> is_handle_within_root(
    const std::filesystem::path& root, const unique_file_handle& handle);

}  // namespace qcore::security
