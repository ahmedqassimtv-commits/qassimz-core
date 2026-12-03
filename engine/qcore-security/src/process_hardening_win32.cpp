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
      return GENERIC_WRITE;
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

qcore::result<void> secure_data_directory(
    const std::filesystem::path& directory) {
  if (directory.empty()) {
    return qcore::result<void>::err(security_error(
        qcore::errors::kInvalidArgument, "directory path must not be empty"));
  }

  // If the target path already exists as a reparse point (junction/symlink),
  // fail closed before create_directories can traverse it.
  const DWORD pre_attrs = ::GetFileAttributesW(directory.c_str());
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
    std::filesystem::create_directories(directory, ec);
    if (ec) {
      return qcore::result<void>::err(security_error(
          qcore::errors::kIoError,
          "failed to create data directory: " + ec.message()));
    }
  }

  // Open the directory handle without following reparse points and apply the
  // protected current-user-only DACL directly to the handle (no path TOCTOU).
  HANDLE raw_dir = ::CreateFileW(
      directory.c_str(), READ_CONTROL | WRITE_DAC,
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

  return qcore::result<void>::ok();
}

qcore::result<unique_file_handle> open_file_no_reparse(
    const std::filesystem::path& path, open_file_options options) {
  if (path.empty()) {
    return qcore::result<unique_file_handle>::err(security_error(
        qcore::errors::kInvalidArgument, "file path must not be empty"));
  }

  const DWORD desired_access = map_file_access(options.access);
  const DWORD share_mode = map_file_share(options.share);

  // FILE_FLAG_BACKUP_SEMANTICS allows opening directory junctions too so they
  // are diagnosed deterministically as kSecurityReparsePointRejected instead
  // of failing earlier with ERROR_ACCESS_DENIED.
  HANDLE raw_handle = ::CreateFileW(
      path.c_str(), desired_access, share_mode, nullptr, OPEN_EXISTING,
      FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT |
          FILE_FLAG_BACKUP_SEMANTICS,
      nullptr);
  if (raw_handle == INVALID_HANDLE_VALUE) {
    const DWORD open_error = ::GetLastError();
    if (open_error == ERROR_ACCESS_DENIED) {
      const DWORD attrs = ::GetFileAttributesW(path.c_str());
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

qcore::result<bool> is_handle_within_root(
    const std::filesystem::path& root, const unique_file_handle& handle) {
  if (root.empty() || !handle) {
    return qcore::result<bool>::err(security_error(
        qcore::errors::kInvalidArgument,
        "root path and file handle must not be empty"));
  }

  HANDLE raw_root = ::CreateFileW(
      root.c_str(), FILE_READ_ATTRIBUTES,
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

}  // namespace qcore::security
