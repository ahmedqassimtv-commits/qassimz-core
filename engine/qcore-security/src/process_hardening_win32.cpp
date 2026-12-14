// Windows implementation of qcore::security::process_hardening (Phase 05 PR 1).
//
// All Win32 headers live here (never in public headers). Every HANDLE and PACL
// is owned by an RAII guard with a noexcept deleter.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <Aclapi.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/process_hardening.hpp"

namespace qcore::security {
namespace {

qcore::error security_error(int code, const std::string& message) {
  return qcore::make_error(code, message, "qcore.security");
}

qcore::error win32_error(int code, const std::string& what, DWORD win32_code) {
  return security_error(
      code, what + " (win32=" + std::to_string(win32_code) + ")");
}

void close_native_handle(void* native_handle) noexcept {
  if (native_handle != nullptr) {
    HANDLE raw = native_handle;
    if (raw != INVALID_HANDLE_VALUE) {
      static_cast<void>(::CloseHandle(raw));
    }
  }
}

struct local_acl_guard {
  PACL acl = nullptr;
  local_acl_guard() noexcept = default;
  ~local_acl_guard() noexcept {
    if (acl != nullptr) {
      static_cast<void>(::LocalFree(acl));
      acl = nullptr;
    }
  }
  local_acl_guard(const local_acl_guard&) = delete;
  local_acl_guard& operator=(const local_acl_guard&) = delete;
  local_acl_guard(local_acl_guard&&) = delete;
  local_acl_guard& operator=(local_acl_guard&&) = delete;
};

qcore::result<std::vector<std::uint8_t>> current_user_sid() {
  HANDLE raw_token = nullptr;
  if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &raw_token) ==
      FALSE) {
    return qcore::result<std::vector<std::uint8_t>>::err(win32_error(
        errors::kSecurityDaclFailed, "OpenProcessToken failed",
        ::GetLastError()));
  }
  unique_file_handle token(raw_token);

  DWORD size = 0;
  static_cast<void>(
      ::GetTokenInformation(token.native_handle(), TokenUser, nullptr, 0,
                            &size));
  const DWORD size_error = ::GetLastError();
  if (size_error != ERROR_INSUFFICIENT_BUFFER || size == 0) {
    return qcore::result<std::vector<std::uint8_t>>::err(win32_error(
        errors::kSecurityDaclFailed, "GetTokenInformation size query failed",
        size_error));
  }

  std::vector<std::uint8_t> token_buffer(static_cast<std::size_t>(size));
  if (::GetTokenInformation(token.native_handle(), TokenUser,
                            token_buffer.data(), size, &size) == FALSE) {
    return qcore::result<std::vector<std::uint8_t>>::err(win32_error(
        errors::kSecurityDaclFailed, "GetTokenInformation failed",
        ::GetLastError()));
  }

  const auto* user =
      reinterpret_cast<const TOKEN_USER*>(token_buffer.data());
  if (user->User.Sid == nullptr || ::IsValidSid(user->User.Sid) == FALSE) {
    return qcore::result<std::vector<std::uint8_t>>::err(security_error(
        errors::kSecurityDaclFailed, "current process token SID is invalid"));
  }

  const DWORD sid_length = ::GetLengthSid(user->User.Sid);
  std::vector<std::uint8_t> sid_bytes(static_cast<std::size_t>(sid_length));
  if (::CopySid(sid_length, sid_bytes.data(), user->User.Sid) == FALSE) {
    return qcore::result<std::vector<std::uint8_t>>::err(win32_error(
        errors::kSecurityDaclFailed, "CopySid failed", ::GetLastError()));
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(sid_bytes));
}

DWORD map_file_access(file_access access) noexcept {
  switch (access) {
    case file_access::read:
      return GENERIC_READ;
    case file_access::write:
      return GENERIC_WRITE | FILE_READ_ATTRIBUTES;
    case file_access::read_write:
      return GENERIC_READ | GENERIC_WRITE;
  }
  return GENERIC_READ;
}

DWORD map_file_share(file_share share) noexcept {
  switch (share) {
    case file_share::none:
      return 0;
    case file_share::read:
      return FILE_SHARE_READ;
    case file_share::read_write:
      return FILE_SHARE_READ | FILE_SHARE_WRITE;
  }
  return FILE_SHARE_READ;
}

// SEC-03: a sharing violation is transient contention (another handle
// holds the object with incompatible sharing), not a permission or
// reparse verdict. It is reported as kIoError naming the violation so
// callers can distinguish "retry later" from "access denied".
qcore::error sharing_violation_error(const std::string& what,
                                     DWORD win32_code) {
  return win32_error(qcore::errors::kIoError,
                     what + " (sharing violation)", win32_code);
}

// Opens one ancestor directory without following reparse points.
// The handle is opened WITHOUT FILE_SHARE_DELETE so the directory
// cannot be renamed or replaced while the caller holds it.
qcore::result<unique_file_handle> open_ancestor_no_reparse(
    const std::filesystem::path& ancestor) {
  HANDLE raw = ::CreateFileW(
      ancestor.c_str(), FILE_READ_ATTRIBUTES,
      FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (raw == INVALID_HANDLE_VALUE) {
    const DWORD open_error = ::GetLastError();
    if (open_error == ERROR_SHARING_VIOLATION) {
      return qcore::result<unique_file_handle>::err(sharing_violation_error(
          "failed to open ancestor directory", open_error));
    }
    if (open_error == ERROR_FILE_NOT_FOUND ||
        open_error == ERROR_PATH_NOT_FOUND) {
      return qcore::result<unique_file_handle>::err(win32_error(
          qcore::errors::kNotFound, "ancestor directory not found",
          open_error));
    }
    if (open_error == ERROR_ACCESS_DENIED) {
      return qcore::result<unique_file_handle>::err(win32_error(
          errors::kSecurityAccessDenied,
          "failed to open ancestor directory", open_error));
    }
    return qcore::result<unique_file_handle>::err(win32_error(
        qcore::errors::kIoError, "failed to open ancestor directory",
        open_error));
  }
  unique_file_handle handle(raw);
  FILE_BASIC_INFO info{};
  if (::GetFileInformationByHandleEx(handle.native_handle(), FileBasicInfo,
                                     &info, sizeof(info)) == FALSE) {
    return qcore::result<unique_file_handle>::err(win32_error(
        qcore::errors::kIoError,
        "GetFileInformationByHandleEx failed on ancestor directory",
        ::GetLastError()));
  }
  if ((info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    return qcore::result<unique_file_handle>::err(security_error(
        errors::kSecurityReparsePointRejected,
        "ancestor directory must not be a reparse point"));
  }
  if ((info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
    return qcore::result<unique_file_handle>::err(security_error(
        qcore::errors::kInvalidArgument,
        "ancestor path component is not a directory"));
  }
  return qcore::result<unique_file_handle>::ok(std::move(handle));
}

// SEC-01: verifies every ancestor directory of `absolute_path`
// (excluding the final component) without following reparse points.
// Verified ancestor handles are appended to `held` so no ancestor can
// be swapped for a junction between verification and the caller's
// final open. With `stop_at_missing`, the first nonexistent ancestor
// ends the walk successfully (the caller is about to create the rest
// under the held, verified prefix); otherwise a missing ancestor is
// kNotFound.
qcore::result<void> verify_ancestors_no_reparse(
    const std::filesystem::path& absolute_path, bool stop_at_missing,
    std::vector<unique_file_handle>& held) {
  std::filesystem::path prefix;
  for (const std::filesystem::path& part : absolute_path) {
    prefix /= part;
    if (prefix == absolute_path) {
      break;  // final component: the caller's own open checks it
    }
    // Skip bare drive-letter ("C:"), bare UNC server ("\\server"), and
    // UNC server root ("\\server\") prefixes: none of them is an openable
    // filesystem directory (CreateFileW on "C:" opens the drive's CWD, and
    // CreateFileW on "\\server" or "\\server\" fails with ERROR_BAD_PATHNAME).
    if (!prefix.has_root_directory()) {
      continue;
    }
    const std::wstring root_name = prefix.root_name().native();
    const bool is_unc =
        root_name.size() >= 2 && root_name[0] == L'\\' && root_name[1] == L'\\';
    if (is_unc && prefix.relative_path().empty()) {
      continue;
    }
    const std::filesystem::path to_open =
        (is_unc && prefix.parent_path() == prefix.root_path())
            ? (prefix / L"")
            : prefix;
    auto opened = open_ancestor_no_reparse(to_open);
    if (!opened.has_value()) {
      if (stop_at_missing &&
          opened.error().code == qcore::errors::kNotFound) {
        return qcore::result<void>::ok();
      }
      return qcore::result<void>::err(opened.error());
    }
    held.push_back(std::move(opened).take_value());
  }
  return qcore::result<void>::ok();
}

std::size_t path_component_count(const std::filesystem::path& path) {
  std::size_t count = 0;
  for (const std::filesystem::path& part : path) {
    if (!part.native().empty() && part.native() != L"\\") {
      ++count;
    }
  }
  return count;
}

// SEC-03: the object behind `handle` must be a DIRECT child of the
// directory behind `parent_handle`, judged on final paths read from
// the handles themselves. Component count + containment together
// prove no reparse redirection happened, while still accepting 8.3
// short-name aliases (the final path carries the long name, and the
// parent prefix still matches component-wise).
qcore::result<void> verify_direct_child_of_parent(
    const unique_file_handle& handle,
    const unique_file_handle& parent_handle);

// Lexically absolute form (defined with verify_direct_child_of_parent
// below, after final_path_of_handle).
qcore::result<std::filesystem::path> lexical_absolute(
    const std::filesystem::path& path);

}  // namespace

unique_file_handle::unique_file_handle(void* native_handle) noexcept
    : handle_(native_handle == INVALID_HANDLE_VALUE ? nullptr : native_handle) {
}

unique_file_handle::~unique_file_handle() noexcept { reset(); }

unique_file_handle::unique_file_handle(unique_file_handle&& other) noexcept
    : handle_(other.release()) {}

unique_file_handle& unique_file_handle::operator=(
    unique_file_handle&& other) noexcept {
  if (this != &other) {
    reset(other.release());
  }
  return *this;
}

void* unique_file_handle::release() noexcept {
  return std::exchange(handle_, nullptr);
}

void unique_file_handle::reset(void* native_handle) noexcept {
  void* normalized =
      native_handle == INVALID_HANDLE_VALUE ? nullptr : native_handle;
  if (handle_ == normalized) {
    return;
  }
  close_native_handle(handle_);
  handle_ = normalized;
}

qcore::result<void> harden_dll_loading(dll_search_scope scope) {
  // Remove the current working directory from the legacy DLL search path first.
  if (::SetDllDirectoryW(L"") == FALSE) {
    return qcore::result<void>::err(win32_error(
        errors::kSecurityDllHardeningFailed, "SetDllDirectoryW(L\"\") failed",
        ::GetLastError()));
  }

  DWORD flags = LOAD_LIBRARY_SEARCH_SYSTEM32;
  if (scope == dll_search_scope::system32_and_application_dir) {
    flags |= LOAD_LIBRARY_SEARCH_APPLICATION_DIR;
  }

  if (::SetDefaultDllDirectories(flags) == FALSE) {
    return qcore::result<void>::err(win32_error(
        errors::kSecurityDllHardeningFailed,
        "SetDefaultDllDirectories failed", ::GetLastError()));
  }
  return qcore::result<void>::ok();
}

namespace {

// Re-applies the protected DACL to every pre-existing child of the data
// directory (direct and nested). Setting the DACL on the directory alone
// leaves explicit ACEs on existing children untouched, so a child created
// before the directory was secured would keep weaker access. Any reparse
// point among the children is refused: following it could redirect the
// DACL change (or later data access) outside the secured tree.
qcore::result<void> apply_dacl_to_existing_children(
    const std::filesystem::path& dir, PACL acl) {
  std::wstring pattern = dir.wstring();
  if (pattern.empty() || pattern.back() != L'\\') {
    pattern += L'\\';
  }
  pattern += L'*';
  WIN32_FIND_DATAW find_data{};
  HANDLE find_handle = ::FindFirstFileW(pattern.c_str(), &find_data);
  if (find_handle == INVALID_HANDLE_VALUE) {
    const DWORD error = ::GetLastError();
    if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
      return qcore::result<void>::ok();
    }
    return qcore::result<void>::err(win32_error(
        errors::kSecurityDaclFailed,
        "enumerating data directory children failed", error));
  }
  std::vector<std::filesystem::path> children;
  qcore::result<void> outcome = qcore::result<void>::ok();
  do {
    const std::wstring name = find_data.cFileName;
    if (name == L"." || name == L"..") {
      continue;
    }
    if ((find_data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
      outcome = qcore::result<void>::err(security_error(
          errors::kSecurityReparsePointRejected,
          "data directory contains a reparse point; refusing to "
          "secure it"));
      break;
    }
    children.push_back(dir / std::filesystem::path(name));
  } while (::FindNextFileW(find_handle, &find_data) != FALSE);
  if (outcome.has_value()) {
    const DWORD error = ::GetLastError();
    if (error != ERROR_NO_MORE_FILES) {
      outcome = qcore::result<void>::err(win32_error(
          errors::kSecurityDaclFailed,
          "enumerating data directory children failed", error));
    }
  }
  ::FindClose(find_handle);
  if (!outcome.has_value()) {
    return outcome;
  }
  for (const auto& child : children) {
    HANDLE raw = ::CreateFileW(
        child.c_str(), WRITE_DAC | READ_CONTROL,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (raw == INVALID_HANDLE_VALUE) {
      const DWORD open_error = ::GetLastError();
      if (open_error == ERROR_FILE_NOT_FOUND ||
          open_error == ERROR_PATH_NOT_FOUND) {
        // Transient child removed between FindNextFileW and CreateFileW
        // (e.g., WebView2 temp/lock file). Nothing remains to secure.
        continue;
      }
      return qcore::result<void>::err(win32_error(
          errors::kSecurityDaclFailed,
          "opening data directory child failed", open_error));
    }
    unique_file_handle handle(raw);
    FILE_BASIC_INFO info{};
    if (::GetFileInformationByHandleEx(handle.native_handle(), FileBasicInfo,
                                       &info, sizeof(info)) == FALSE) {
      return qcore::result<void>::err(win32_error(
          qcore::errors::kIoError,
          "GetFileInformationByHandleEx failed on data directory child",
          ::GetLastError()));
    }
    if ((info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
      return qcore::result<void>::err(security_error(
          errors::kSecurityReparsePointRejected,
          "data directory child is a reparse point; refusing to "
          "secure it"));
    }
    const DWORD status = ::SetSecurityInfo(
        handle.native_handle(), SE_FILE_OBJECT,
        DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
        nullptr, nullptr, acl, nullptr);
    if (status != ERROR_SUCCESS) {
      return qcore::result<void>::err(win32_error(
          errors::kSecurityDaclFailed,
          "applying DACL to data directory child failed", status));
    }
    if ((info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
      qcore::result<void> nested =
          apply_dacl_to_existing_children(child, acl);
      if (!nested.has_value()) {
        return nested;
      }
    }
  }
  return qcore::result<void>::ok();
}

}  // namespace

qcore::result<void> secure_data_directory(
    const std::filesystem::path& directory) {
  if (directory.empty()) {
    return qcore::result<void>::err(security_error(
        qcore::errors::kInvalidArgument, "directory path must not be empty"));
  }

  auto absolute_result = lexical_absolute(directory);
  if (!absolute_result.has_value()) {
    return qcore::result<void>::err(absolute_result.error());
  }
  const std::filesystem::path absolute =
      std::move(absolute_result).take_value();

  // SEC-01 phase 1: verify every EXISTING ancestor without following
  // reparse points, holding the verified handles open (no delete
  // sharing) so create_directories below can never traverse a
  // junction planted in a parent component.
  std::vector<unique_file_handle> held_ancestors;
  auto ancestors_first =
      verify_ancestors_no_reparse(absolute, true, held_ancestors);
  if (!ancestors_first.has_value()) {
    return ancestors_first;
  }

  // If the target path already exists as a reparse point (junction/symlink),
  // fail closed before create_directories can traverse it.
  const DWORD pre_attrs = ::GetFileAttributesW(absolute.c_str());
  if (pre_attrs != INVALID_FILE_ATTRIBUTES) {
    if ((pre_attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
      return qcore::result<void>::err(security_error(
          errors::kSecurityReparsePointRejected,
          "data directory must not be a reparse point"));
    }
    if ((pre_attrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
      return qcore::result<void>::err(security_error(
          qcore::errors::kInvalidArgument,
          "data directory path refers to a non-directory"));
    }
  } else {
    std::error_code ec;
    std::filesystem::create_directories(absolute, ec);
    if (ec) {
      return qcore::result<void>::err(security_error(
          qcore::errors::kIoError,
          "failed to create data directory: " + ec.message()));
    }
  }

  // SEC-01 phase 2: now that every ancestor exists, verify the full
  // chain again (catches anything swapped in during creation) and
  // hold it through the DACL update.
  std::vector<unique_file_handle> held_parents;
  auto ancestors_full =
      verify_ancestors_no_reparse(absolute, false, held_parents);
  if (!ancestors_full.has_value()) {
    return ancestors_full;
  }

  // Open the directory handle without following reparse points and apply the
  // protected current-user-only DACL directly to the handle (no path TOCTOU).
  HANDLE raw_dir = ::CreateFileW(
      absolute.c_str(), READ_CONTROL | WRITE_DAC,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING,
      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (raw_dir == INVALID_HANDLE_VALUE) {
    const DWORD open_error = ::GetLastError();
    const int code = open_error == ERROR_ACCESS_DENIED
                         ? errors::kSecurityAccessDenied
                         : errors::kSecurityDaclFailed;
    return qcore::result<void>::err(win32_error(
        code, "failed to open data directory for DACL update", open_error));
  }
  unique_file_handle dir_handle(raw_dir);

  FILE_BASIC_INFO basic_info{};
  if (::GetFileInformationByHandleEx(dir_handle.native_handle(), FileBasicInfo,
                                     &basic_info, sizeof(basic_info)) ==
      FALSE) {
    return qcore::result<void>::err(win32_error(
        errors::kSecurityDaclFailed,
        "GetFileInformationByHandleEx failed on directory", ::GetLastError()));
  }
  if ((basic_info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    return qcore::result<void>::err(security_error(
        errors::kSecurityReparsePointRejected,
        "data directory handle refers to a reparse point"));
  }
  if ((basic_info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
    return qcore::result<void>::err(security_error(
        qcore::errors::kInvalidArgument,
        "data directory handle does not refer to a directory"));
  }

  // SEC-03: the directory behind this handle must be a direct child
  // of the verified parent (final paths, same handles).
  if (!held_parents.empty()) {
    const auto child_check =
        verify_direct_child_of_parent(dir_handle, held_parents.back());
    if (!child_check.has_value()) {
      return child_check;
    }
  }

  auto sid_result = current_user_sid();
  if (!sid_result.has_value()) {
    return qcore::result<void>::err(sid_result.error());
  }
  std::vector<std::uint8_t> sid_bytes = std::move(sid_result).take_value();

  struct allocated_sid_guard {
    PSID sid = nullptr;
    allocated_sid_guard() noexcept = default;
    ~allocated_sid_guard() noexcept {
      if (sid != nullptr) {
        static_cast<void>(::FreeSid(sid));
        sid = nullptr;
      }
    }
    allocated_sid_guard(const allocated_sid_guard&) = delete;
    allocated_sid_guard& operator=(const allocated_sid_guard&) = delete;
    allocated_sid_guard(allocated_sid_guard&&) = delete;
    allocated_sid_guard& operator=(allocated_sid_guard&&) = delete;
  };

  // Explicit well-known SIDs required so Windows Defender, WER, backup, and
  // local administrative tools keep access while unprivileged local users
  // (A1) are completely excluded by PROTECTED_DACL_SECURITY_INFORMATION.
  SID_IDENTIFIER_AUTHORITY nt_authority = SECURITY_NT_AUTHORITY;
  allocated_sid_guard system_sid;
  if (::AllocateAndInitializeSid(&nt_authority, 1, SECURITY_LOCAL_SYSTEM_RID, 0,
                                 0, 0, 0, 0, 0, 0, &system_sid.sid) == FALSE) {
    return qcore::result<void>::err(win32_error(
        errors::kSecurityDaclFailed,
        "AllocateAndInitializeSid(SYSTEM) failed", ::GetLastError()));
  }
  allocated_sid_guard admins_sid;
  if (::AllocateAndInitializeSid(&nt_authority, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                 DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0,
                                 &admins_sid.sid) == FALSE) {
    return qcore::result<void>::err(win32_error(
        errors::kSecurityDaclFailed,
        "AllocateAndInitializeSid(Administrators) failed", ::GetLastError()));
  }

  // Use concrete FILE_ALL_ACCESS (rather than generic GENERIC_ALL) so NTFS
  // keeps each inheritable ACE unsplit. Intentional full replacement (not
  // merge): revokes any weak/inherited ACEs on app-owned data directories.
  std::vector<EXPLICIT_ACCESSW> entries;
  entries.reserve(3);

  auto append_ace = [&entries](PSID trustee_sid, TRUSTEE_TYPE trustee_type) {
    EXPLICIT_ACCESSW entry{};
    entry.grfAccessPermissions = FILE_ALL_ACCESS;
    entry.grfAccessMode = SET_ACCESS;
    entry.grfInheritance = OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE;
    entry.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    entry.Trustee.TrusteeType = trustee_type;
    entry.Trustee.ptstrName = static_cast<LPWSTR>(trustee_sid);
    entries.push_back(entry);
  };

  append_ace(sid_bytes.data(), TRUSTEE_IS_USER);
  if (::EqualSid(sid_bytes.data(), system_sid.sid) == FALSE) {
    append_ace(system_sid.sid, TRUSTEE_IS_WELL_KNOWN_GROUP);
  }
  if (::EqualSid(sid_bytes.data(), admins_sid.sid) == FALSE) {
    append_ace(admins_sid.sid, TRUSTEE_IS_WELL_KNOWN_GROUP);
  }

  // SEC-02: verify the owner SID before replacing the DACL. The
  // owner of an object can always rewrite its DACL, so applying our
  // protected DACL to a directory owned by an untrusted SID (e.g.
  // pre-created by another local user) would leave that owner in
  // control. Trusted owners: the current user, SYSTEM, Administrators.
  {
    PSID owner_sid = nullptr;
    PSECURITY_DESCRIPTOR raw_sd = nullptr;
    const DWORD owner_status = ::GetSecurityInfo(
        dir_handle.native_handle(), SE_FILE_OBJECT,
        OWNER_SECURITY_INFORMATION, &owner_sid, nullptr, nullptr, nullptr,
        &raw_sd);
    if (owner_status != ERROR_SUCCESS) {
      const int code = owner_status == ERROR_ACCESS_DENIED
                           ? errors::kSecurityAccessDenied
                           : errors::kSecurityDaclFailed;
      return qcore::result<void>::err(win32_error(
          code, "GetSecurityInfo failed on data directory", owner_status));
    }
    struct sd_guard {
      PSECURITY_DESCRIPTOR sd = nullptr;
      sd_guard() noexcept = default;
      ~sd_guard() noexcept {
        if (sd != nullptr) {
          static_cast<void>(::LocalFree(sd));
        }
      }
      sd_guard(const sd_guard&) = delete;
      sd_guard& operator=(const sd_guard&) = delete;
      sd_guard(sd_guard&&) = delete;
      sd_guard& operator=(sd_guard&&) = delete;
    } guard;
    guard.sd = raw_sd;
    if (!detail::owner_sid_is_trusted(owner_sid, sid_bytes.data(),
                                      system_sid.sid, admins_sid.sid)) {
      return qcore::result<void>::err(security_error(
          errors::kSecurityAccessDenied,
          "data directory is owned by an untrusted SID; refusing to "
          "replace its DACL"));
    }
  }

  local_acl_guard acl_guard;
  const DWORD acl_status = ::SetEntriesInAclW(
      static_cast<ULONG>(entries.size()), entries.data(), nullptr,
      &acl_guard.acl);
  if (acl_status != ERROR_SUCCESS) {
    return qcore::result<void>::err(win32_error(
        errors::kSecurityDaclFailed, "SetEntriesInAclW failed", acl_status));
  }

  const DWORD sec_status = ::SetSecurityInfo(
      dir_handle.native_handle(), SE_FILE_OBJECT,
      DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION, nullptr,
      nullptr, acl_guard.acl, nullptr);
  if (sec_status != ERROR_SUCCESS) {
    const int code = sec_status == ERROR_ACCESS_DENIED
                         ? errors::kSecurityAccessDenied
                         : errors::kSecurityDaclFailed;
    return qcore::result<void>::err(win32_error(
        code, "SetSecurityInfo failed on data directory", sec_status));
  }

  qcore::result<void> children_result =
      apply_dacl_to_existing_children(absolute, acl_guard.acl);
  if (!children_result.has_value()) {
    return children_result;
  }
  return qcore::result<void>::ok();
}

qcore::result<unique_file_handle> open_file_no_reparse(
    const std::filesystem::path& path, open_file_options options) {
  if (path.empty()) {
    return qcore::result<unique_file_handle>::err(security_error(
        qcore::errors::kInvalidArgument, "file path must not be empty"));
  }

  auto absolute_result = lexical_absolute(path);
  if (!absolute_result.has_value()) {
    return qcore::result<unique_file_handle>::err(absolute_result.error());
  }
  const std::filesystem::path absolute =
      std::move(absolute_result).take_value();

  // SEC-01: verify and hold every ancestor directory first, so the
  // final open below cannot be redirected by a parent junction. A caller inside
  // an AppContainer cannot do this - its grant covers one directory, not the
  // chain above it - and asks to skip it; the final-path comparison the callers
  // of that option make is what carries the property then (REG-264).
  std::vector<unique_file_handle> held_ancestors;
  if (!options.allow_unverifiable_ancestors) {
    const auto ancestors =
        verify_ancestors_no_reparse(absolute, false, held_ancestors);
    if (!ancestors.has_value()) {
      return qcore::result<unique_file_handle>::err(ancestors.error());
    }
  }

  const DWORD desired_access = map_file_access(options.access);
  const DWORD share_mode = map_file_share(options.share);

  // FILE_FLAG_BACKUP_SEMANTICS allows opening directory junctions too so they
  // are diagnosed deterministically as kSecurityReparsePointRejected instead
  // of failing earlier with ERROR_ACCESS_DENIED.
  HANDLE raw_handle = ::CreateFileW(
      absolute.c_str(), desired_access, share_mode, nullptr, OPEN_EXISTING,
      FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT |
          FILE_FLAG_BACKUP_SEMANTICS,
      nullptr);
  if (raw_handle == INVALID_HANDLE_VALUE) {
    const DWORD open_error = ::GetLastError();
    if (open_error == ERROR_SHARING_VIOLATION) {
      return qcore::result<unique_file_handle>::err(
          sharing_violation_error("CreateFileW failed", open_error));
    }
    if (open_error == ERROR_ACCESS_DENIED) {
      const DWORD attrs = ::GetFileAttributesW(absolute.c_str());
      if (attrs != INVALID_FILE_ATTRIBUTES &&
          (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return qcore::result<unique_file_handle>::err(security_error(
            errors::kSecurityReparsePointRejected,
            "refused to open reparse point"));
      }
      return qcore::result<unique_file_handle>::err(win32_error(
          errors::kSecurityAccessDenied, "CreateFileW access denied",
          open_error));
    }
    if (open_error == ERROR_FILE_NOT_FOUND ||
        open_error == ERROR_PATH_NOT_FOUND) {
      return qcore::result<unique_file_handle>::err(win32_error(
          qcore::errors::kNotFound, "file not found", open_error));
    }
    return qcore::result<unique_file_handle>::err(
        win32_error(qcore::errors::kIoError, "CreateFileW failed", open_error));
  }

  unique_file_handle file_handle(raw_handle);
  FILE_BASIC_INFO basic_info{};
  if (::GetFileInformationByHandleEx(file_handle.native_handle(), FileBasicInfo,
                                     &basic_info, sizeof(basic_info)) ==
      FALSE) {
    return qcore::result<unique_file_handle>::err(win32_error(
        qcore::errors::kIoError, "GetFileInformationByHandleEx failed",
        ::GetLastError()));
  }

  if ((basic_info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    return qcore::result<unique_file_handle>::err(security_error(
        errors::kSecurityReparsePointRejected,
        "refused to open reparse point"));
  }
  if ((basic_info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    return qcore::result<unique_file_handle>::err(security_error(
        qcore::errors::kInvalidArgument,
        "open_file_no_reparse requires a regular file, not a directory"));
  }

  // SEC-03: final path on this same handle must be a direct child of
  // the verified parent's final path.
  if (!held_ancestors.empty()) {
    const auto child_check =
        verify_direct_child_of_parent(file_handle, held_ancestors.back());
    if (!child_check.has_value()) {
      return qcore::result<unique_file_handle>::err(child_check.error());
    }
  }

  return qcore::result<unique_file_handle>::ok(std::move(file_handle));
}

qcore::result<std::filesystem::path> final_path_of_handle(
    const unique_file_handle& handle) {
  if (!handle) {
    return qcore::result<std::filesystem::path>::err(security_error(
        qcore::errors::kInvalidArgument, "handle must not be empty"));
  }

  const DWORD needed = ::GetFinalPathNameByHandleW(
      handle.native_handle(), nullptr, 0,
      FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
  if (needed == 0) {
    return qcore::result<std::filesystem::path>::err(win32_error(
        qcore::errors::kIoError, "GetFinalPathNameByHandleW size query failed",
        ::GetLastError()));
  }

  std::wstring buffer(static_cast<std::size_t>(needed), L'\0');
  const DWORD written = ::GetFinalPathNameByHandleW(
      handle.native_handle(), buffer.data(), needed,
      FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
  if (written == 0 || written >= needed) {
    return qcore::result<std::filesystem::path>::err(win32_error(
        qcore::errors::kIoError, "GetFinalPathNameByHandleW failed",
        ::GetLastError()));
  }

  buffer.resize(static_cast<std::size_t>(written));
  return qcore::result<std::filesystem::path>::ok(
      std::filesystem::path(std::move(buffer)));
}

namespace {

qcore::result<void> verify_direct_child_of_parent(
    const unique_file_handle& handle,
    const unique_file_handle& parent_handle) {
  auto child_final = final_path_of_handle(handle);
  if (!child_final.has_value()) {
    return qcore::result<void>::err(child_final.error());
  }
  auto parent_final = final_path_of_handle(parent_handle);
  if (!parent_final.has_value()) {
    return qcore::result<void>::err(parent_final.error());
  }
  const std::filesystem::path child = std::move(child_final).take_value();
  const std::filesystem::path parent = std::move(parent_final).take_value();
  const bool direct_child =
      path_component_count(child) == path_component_count(parent) + 1 &&
      is_path_within(path_containment_query{parent, child});
  if (!direct_child) {
    return qcore::result<void>::err(security_error(
        errors::kSecurityReparsePointRejected,
        "final path is not a direct child of the verified parent "
        "(reparse redirection)"));
  }
  return qcore::result<void>::ok();
}

// Lexically absolute form (GetFullPathNameW via std::filesystem):
// resolves "." and ".." without touching the filesystem, so no
// reparse point is ever followed by canonicalization itself.
qcore::result<std::filesystem::path> lexical_absolute(
    const std::filesystem::path& path) {
  std::error_code ec;
  std::filesystem::path absolute = std::filesystem::absolute(path, ec);
  if (ec) {
    return qcore::result<std::filesystem::path>::err(security_error(
        qcore::errors::kIoError,
        "failed to absolutize path: " + ec.message()));
  }
  // Strip trailing separators ("C:\dir\sub\" -> "C:\dir\sub") while
  // preserving root paths ("C:\") so ancestor walks treat "sub" as the
  // final component rather than an ancestor of an empty filename.
  while (!absolute.has_filename() && absolute != absolute.root_path()) {
    absolute = absolute.parent_path();
  }
  return qcore::result<std::filesystem::path>::ok(std::move(absolute));
}

}  // namespace

qcore::result<bool> is_handle_within_root(
    const std::filesystem::path& root, const unique_file_handle& handle) {
  if (root.empty() || !handle) {
    return qcore::result<bool>::err(security_error(
        qcore::errors::kInvalidArgument,
        "root path and file handle must not be empty"));
  }

  auto absolute_result = lexical_absolute(root);
  if (!absolute_result.has_value()) {
    return qcore::result<bool>::err(absolute_result.error());
  }
  const std::filesystem::path absolute_root =
      std::move(absolute_result).take_value();

  // SEC-01: the root's own ancestors are verified and held too — a
  // junction above the root would otherwise silently move the root.
  std::vector<unique_file_handle> held_ancestors;
  const auto ancestors =
      verify_ancestors_no_reparse(absolute_root, false, held_ancestors);
  if (!ancestors.has_value()) {
    return qcore::result<bool>::err(ancestors.error());
  }

  HANDLE raw_root = ::CreateFileW(
      absolute_root.c_str(), FILE_READ_ATTRIBUTES,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING,
      FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (raw_root == INVALID_HANDLE_VALUE) {
    const DWORD open_error = ::GetLastError();
    const int code = (open_error == ERROR_FILE_NOT_FOUND ||
                      open_error == ERROR_PATH_NOT_FOUND)
                         ? qcore::errors::kNotFound
                         : qcore::errors::kIoError;
    return qcore::result<bool>::err(
        win32_error(code, "failed to open root directory handle", open_error));
  }
  unique_file_handle root_handle(raw_root);

  FILE_BASIC_INFO root_info{};
  if (::GetFileInformationByHandleEx(root_handle.native_handle(), FileBasicInfo,
                                     &root_info, sizeof(root_info)) == FALSE) {
    return qcore::result<bool>::err(win32_error(
        qcore::errors::kIoError,
        "GetFileInformationByHandleEx failed on root directory",
        ::GetLastError()));
  }
  if ((root_info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    return qcore::result<bool>::err(security_error(
        errors::kSecurityReparsePointRejected,
        "root directory must not be a reparse point"));
  }
  if ((root_info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
    return qcore::result<bool>::err(security_error(
        qcore::errors::kInvalidArgument,
        "root path must refer to a directory"));
  }
  if (!held_ancestors.empty()) {
    const auto child_check =
        verify_direct_child_of_parent(root_handle, held_ancestors.back());
    if (!child_check.has_value()) {
      return qcore::result<bool>::err(child_check.error());
    }
  }

  auto root_final = final_path_of_handle(root_handle);
  if (!root_final.has_value()) {
    return qcore::result<bool>::err(root_final.error());
  }
  auto handle_final = final_path_of_handle(handle);
  if (!handle_final.has_value()) {
    return qcore::result<bool>::err(handle_final.error());
  }

  return qcore::result<bool>::ok(is_path_within(path_containment_query{
      std::move(root_final).take_value(),
      std::move(handle_final).take_value(),
  }));
}

namespace detail {

bool owner_sid_is_trusted(const void* owner_sid, const void* user_sid,
                          const void* system_sid, const void* admins_sid) {
  if (owner_sid == nullptr || user_sid == nullptr || system_sid == nullptr ||
      admins_sid == nullptr) {
    return false;
  }
  PSID owner = static_cast<PSID>(const_cast<void*>(owner_sid));
  return ::EqualSid(owner, static_cast<PSID>(const_cast<void*>(user_sid))) !=
             FALSE ||
         ::EqualSid(owner, static_cast<PSID>(const_cast<void*>(system_sid))) !=
             FALSE ||
         ::EqualSid(owner, static_cast<PSID>(const_cast<void*>(admins_sid))) !=
             FALSE;
}

}  // namespace detail

}  // namespace qcore::security
