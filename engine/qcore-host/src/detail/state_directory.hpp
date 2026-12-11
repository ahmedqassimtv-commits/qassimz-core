// qcore::host::detail — the window-state directory decisions (REG-198).
//
// Kept free of the window and the host so they can be tested without either:
//
//   * classify: what the path says about the state file's parent. A directory
//     that is not there, a path that is not a directory, a reparse point
//     (junction or symlink) and a query that failed are four different facts,
//     and the save reports them as four different outcomes. The check is
//     non-recursive and does not follow links: it looks at each component of
//     the path once (O(depth), never a walk of a subtree).
//   * provision: make the directory at start so the shutdown path never has
//     to. The directory appears at its final path only after it has been
//     secured: it is created and secured under a temporary sibling name and
//     renamed into place, so a failure at any point leaves nothing unsecured
//     at the final path, and the next run cannot mistake it for trusted
//     existing state. Only what this call made is removed on failure, with a
//     non-recursive remove.
//
// Residual race, stated exactly: classification and the later open are two
// operations, so a component could be swapped for a junction between them.
// secure_data_directory had the same window between its checks and the
// caller's later write; holding no handle does not make it wider. What this
// does remove is the unconditional trust of a reparse point that a plain
// existence check would give.
#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <aclapi.h>
#endif

#include "qcore/result.hpp"

namespace qcore::host::detail {

enum class state_directory_status : std::uint8_t {
  present,
  missing,          // nothing at the path, or at an ancestor of it
  not_a_directory,  // something is there and it is not a directory
  reparse_point,    // the path or an ancestor is a junction or symlink
  query_failed,     // the query itself failed (code = the error value)
};

struct state_directory_result {
  state_directory_status status = state_directory_status::missing;
  int code = 0;
};

// The pure mapping from what a no-follow status query reported for ONE
// component.
[[nodiscard]] inline state_directory_result classify_component(
    std::filesystem::file_status status, std::error_code error,
    bool is_reparse_point) noexcept {
  if (status.type() == std::filesystem::file_type::not_found) {
    return {state_directory_status::missing, 0};
  }
  if (error) {
    return {state_directory_status::query_failed, error.value()};
  }
  if (is_reparse_point || status.type() == std::filesystem::file_type::symlink) {
    return {state_directory_status::reparse_point, 0};
  }
  if (status.type() != std::filesystem::file_type::directory) {
    return {state_directory_status::not_a_directory, 0};
  }
  return {state_directory_status::present, 0};
}

// Which path prefixes the classification inspects, and how. This is decided
// on the TEXT of the path, not on std::filesystem's root_name() parsing, which
// differs between standard libraries and does not recognise every Windows
// namespace. The namespaces are:
//   * ordinary: "C:\dir", "\dir". The bare drive "C:" is skipped (it is the
//     drive's working directory, not a directory to query); everything else is
//     queried as written, with NO trailing separator, because a trailing
//     separator makes Win32 follow a junction and would defeat the check.
//   * UNC: "\\server\share\dir". Segments after the leading "\\": one segment
//     (the bare server) is skipped, two (the share root) is queried WITH a
//     trailing separator, the only form Win32 accepts for a share root, and
//     three or more are ordinary.
//   * extended UNC: "\\?\UNC\server\share\dir" (and the NT form "\??\UNC\..."),
//     split the same way after the "UNC" segment.
//   * verbatim drive: "\\?\C:\dir" (and "\??\C:\dir"). The bare "\\?\C:" is
//     skipped, everything below it is ordinary: no trailing separator.
//   * REJECTED on purpose: the device namespace "\\.\...", and a verbatim
//     path that is neither a drive nor UNC (Volume GUID paths,
//     GLOBALROOT, named pipes and the like). A state directory is never one of those, and the
//     segment rules above are not defined for them, so they are reported as a
//     failed query (persistence off) rather than guessed at.
// The previous check (verify_ancestors_no_reparse, process_hardening_win32.cpp
// :215-228) tested only for a leading "\\" and so appended a trailing
// separator at the first level of an extended-length drive path; that is not
// carried over. The split is pure text arithmetic, so it is testable without a
// share or a Windows host; it proves how paths are split, not what Win32 does
// with them.
struct component_plan {
  bool inspect = false;
  bool rejected = false;
  std::wstring query;
};

namespace detail_plan {

[[nodiscard]] inline bool is_sep(wchar_t c) { return c == L'\\' || c == L'/'; }

[[nodiscard]] inline wchar_t lower_ascii(wchar_t c) {
  return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c;
}

[[nodiscard]] inline bool starts_with_word(const std::wstring& text,
                                           std::size_t at,
                                           const wchar_t* word) {
  std::size_t i = 0;
  for (; word[i] != L'\0'; ++i) {
    if (at + i >= text.size() || lower_ascii(text[at + i]) != word[i]) {
      return false;
    }
  }
  return at + i == text.size() || is_sep(text[at + i]);
}

[[nodiscard]] inline std::size_t segments(const std::wstring& text,
                                          std::size_t from) {
  std::size_t count = 0;
  bool in_segment = false;
  for (std::size_t i = from; i < text.size(); ++i) {
    if (is_sep(text[i])) {
      in_segment = false;
    } else if (!in_segment) {
      in_segment = true;
      ++count;
    }
  }
  return count;
}

[[nodiscard]] inline std::wstring without_trailing_separators(
    std::wstring text) {
  while (!text.empty() && is_sep(text.back())) {
    text.pop_back();
  }
  return text;
}

}  // namespace detail_plan

[[nodiscard]] inline component_plan plan_component_text(
    const std::wstring& prefix) {
  using namespace detail_plan;
  const std::wstring bare = without_trailing_separators(prefix);
  const std::size_t n = prefix.size();
  // Where the namespace head ends, and what kind it is.
  enum class kind : std::uint8_t {
    ordinary,
    unc,
    extended_unc,
    verbatim_drive
  };
  kind head = kind::ordinary;
  std::size_t rest = 0;
  const bool two_seps = n >= 2 && is_sep(prefix[0]) && is_sep(prefix[1]);
  const bool nt_form = n >= 4 && prefix[0] == L'\\' && prefix[1] == L'?' &&
                       prefix[2] == L'?' && is_sep(prefix[3]);
  const bool win32_ns = n >= 4 && two_seps &&
                        (prefix[2] == L'?' || prefix[2] == L'.') &&
                        is_sep(prefix[3]);
  if (win32_ns && prefix[2] == L'.') {
    return {false, true, {}};  // device namespace
  }
  if (win32_ns || nt_form) {
    if (starts_with_word(prefix, 4, L"unc")) {
      head = kind::extended_unc;
      rest = 4 + 3;
    } else if (n >= 6 &&
               ((prefix[4] >= L'A' && prefix[4] <= L'Z') ||
                (prefix[4] >= L'a' && prefix[4] <= L'z')) &&
               prefix[5] == L':' && (n == 6 || is_sep(prefix[6]))) {
      head = kind::verbatim_drive;
      rest = 4;
    } else {
      return {false, true, {}};  // some other verbatim path
    }
  } else if (two_seps) {
    head = kind::unc;
    rest = 2;
  }
  switch (head) {
    case kind::unc:
    case kind::extended_unc: {
      const std::size_t count = segments(prefix, rest);
      if (count <= 1) {
        return {false, false, {}};  // nothing, or the bare server
      }
      if (count == 2) {
        return {true, false, bare + L"\\"};  // share root: trailing separator
      }
      return {true, false, bare};
    }
    case kind::verbatim_drive:
      if (segments(prefix, rest) <= 1) {
        return {false, false, {}};  // the bare drive
      }
      return {true, false, bare};
    case kind::ordinary:
      break;
  }
  if (bare.empty() || bare == L"\\??" ||
      (bare.size() == 2 && bare[1] == L':')) {
    return {false, false, {}};  // nothing, or a bare drive
  }
  return {true, false, bare};
}

// The prefixes of an absolute path, shortest first: the text up to each
// separator that follows a non-separator, then the whole path without its
// trailing separators.
[[nodiscard]] inline std::vector<std::wstring> path_prefixes(
    const std::wstring& text) {
  std::vector<std::wstring> out;
  for (std::size_t i = 1; i < text.size(); ++i) {
    if (detail_plan::is_sep(text[i]) && !detail_plan::is_sep(text[i - 1])) {
      out.push_back(text.substr(0, i));
    }
  }
  const std::wstring whole = detail_plan::without_trailing_separators(text);
  if (out.empty() || out.back() != whole) {
    out.push_back(whole);
  }
  return out;
}

// Non-recursive, no-follow classification of `directory` and every existing
// ancestor of it. Windows: GetFileAttributesW does not follow the final
// component, and FILE_ATTRIBUTE_REPARSE_POINT covers junctions and symlinks
// alike (and any other reparse point, as secure_data_directory also refused).
[[nodiscard]] inline state_directory_result classify_state_directory(
    const std::filesystem::path& directory) noexcept {
  try {
    // Lexically absolute, as secure_data_directory made it, so a relative
    // state_file is judged from its real location.
    const std::filesystem::path absolute =
        directory.is_absolute() ? directory
                                : std::filesystem::absolute(directory);
    for (const std::wstring& prefix : path_prefixes(absolute.wstring())) {
      const component_plan plan = plan_component_text(prefix);
      if (plan.rejected) {
        return {state_directory_status::query_failed, 161};  // BAD_PATHNAME
      }
      if (!plan.inspect) {
        continue;
      }
      std::error_code error;
      std::filesystem::file_status status;
      bool reparse = false;
#ifdef _WIN32
      const DWORD attributes = ::GetFileAttributesW(plan.query.c_str());
      if (attributes == INVALID_FILE_ATTRIBUTES) {
        const DWORD last_error = ::GetLastError();
        if (last_error == ERROR_FILE_NOT_FOUND ||
            last_error == ERROR_PATH_NOT_FOUND) {
          return {state_directory_status::missing, 0};
        }
        return {state_directory_status::query_failed,
                static_cast<int>(last_error)};
      }
      reparse = (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
      status = std::filesystem::file_status(
          (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0
              ? std::filesystem::file_type::directory
              : std::filesystem::file_type::regular);
#else
      status = std::filesystem::symlink_status(std::filesystem::path(plan.query), error);
#endif
      const state_directory_result component =
          classify_component(status, error, reparse);
      if (component.status != state_directory_status::present) {
        return component;
      }
    }
    return {state_directory_status::present, 0};
  } catch (...) {
    return {state_directory_status::query_failed, 0};
  }
}

// Moves `from` to `to` and NEVER replaces anything at `to`. Windows:
// MoveFileExW with no flags: no MOVEFILE_REPLACE_EXISTING, and no
// MOVEFILE_COPY_ALLOWED (so it is a same-volume rename, never a copy), which
// fails with ERROR_ALREADY_EXISTS when anything, an empty directory included,
// is at `to`. std::filesystem::rename is not used for this: its replace
// behaviour for directories differs between implementations and versions.
// Elsewhere (the Linux build of the tests; the host ships on Windows) the
// guarantee is a check followed by rename, which is not atomic.
[[nodiscard]] inline std::error_code publish_directory_no_replace(
    const std::filesystem::path& from,
    const std::filesystem::path& to) noexcept {
#ifdef _WIN32
  if (::MoveFileExW(from.c_str(), to.c_str(), 0) != 0) {
    return {};
  }
  return std::error_code(static_cast<int>(::GetLastError()),
                         std::system_category());
#else
  std::error_code error;
  if (std::filesystem::exists(to, error) || error) {
    return error ? error : std::make_error_code(std::errc::file_exists);
  }
  std::filesystem::rename(from, to, error);
  return error;
#endif
}

enum class provision_outcome : std::uint8_t {
  already_present,       // existed; the securing callable was NOT called
  created_and_secured,   // made, secured, and renamed into place
  rejected_reparse_point,  // the path or an ancestor is a junction or symlink
  blocked,               // a non-directory is in the way, or the query failed
  create_failed,         // could not make the parents or the temporary sibling
  secure_failed,         // the callable failed; the temporary sibling removed
  rename_failed,         // secured, but could not be moved into place
};

[[nodiscard]] inline const char* provision_outcome_name(
    provision_outcome outcome) noexcept {
  switch (outcome) {
    case provision_outcome::already_present:
      return "already_present";
    case provision_outcome::created_and_secured:
      return "created_and_secured";
    case provision_outcome::rejected_reparse_point:
      return "rejected_reparse_point";
    case provision_outcome::blocked:
      return "blocked";
    case provision_outcome::create_failed:
      return "create_failed";
    case provision_outcome::secure_failed:
      return "secure_failed";
    case provision_outcome::rename_failed:
      return "rename_failed";
  }
  return "unknown";
}

struct provision_result {
  provision_outcome outcome = provision_outcome::already_present;
  int code = 0;
  // True when a temporary sibling this call made could not be removed. The
  // final path is untouched either way: it does not exist in that case.
  bool temporary_left = false;
};

using secure_directory_fn =
    std::function<qcore::result<void>(const std::filesystem::path&)>;

// A name that is unlikely to repeat across runs, for the temporary sibling.
[[nodiscard]] inline std::string provisioning_token() {
  return std::to_string(static_cast<std::uint64_t>(
      std::chrono::steady_clock::now().time_since_epoch().count()));
}

[[nodiscard]] inline provision_result provision_state_directory(
    const std::filesystem::path& directory,
    const secure_directory_fn& secure, const std::string& token) {
  const state_directory_result before = classify_state_directory(directory);
  switch (before.status) {
    case state_directory_status::present:
      return {provision_outcome::already_present, 0, false};
    case state_directory_status::reparse_point:
      return {provision_outcome::rejected_reparse_point, 0, false};
    case state_directory_status::not_a_directory:
    case state_directory_status::query_failed:
      return {provision_outcome::blocked, before.code, false};
    case state_directory_status::missing:
      break;
  }
  std::error_code error;
  std::filesystem::create_directories(directory.parent_path(), error);
  if (error) {
    return {provision_outcome::create_failed, error.value(), false};
  }
  std::filesystem::path temporary = directory;
  temporary += ".provisioning-" + token;
  const bool made = std::filesystem::create_directory(temporary, error);
  if (error || !made) {
    return {provision_outcome::create_failed, error ? error.value() : 0,
            false};
  }
  // Removes only the sibling this call made, and only if it is empty.
  const auto remove_temporary = [&temporary]() noexcept {
    std::error_code remove_error;
    return std::filesystem::remove(temporary, remove_error) && !remove_error;
  };
  const qcore::result<void> secured = secure(temporary);
  if (!secured.has_value()) {
    const bool removed = remove_temporary();
    return {provision_outcome::secure_failed, secured.error().code, !removed};
  }
  error = publish_directory_no_replace(temporary, directory);
  if (error) {
    const int code = error.value();
    const bool removed = remove_temporary();
    // Someone else made the directory in the meantime: it is theirs, and it
    // is left exactly as found.
    if (classify_state_directory(directory).status ==
        state_directory_status::present) {
      return {provision_outcome::already_present, 0, !removed};
    }
    return {provision_outcome::rename_failed, code, !removed};
  }
  return {provision_outcome::created_and_secured, 0, false};
}

// ---------------------------------------------------------------------------
// Startup-only, READ-ONLY check of an EXISTING, host-derived state directory.
//
// provision_state_directory accepts a directory that already exists and never
// changes it. The old teardown save rewrote its DACL on every run, so a
// derived directory (%LOCALAPPDATA%\<app_id>\host) that was never hardened
// used to be repaired at the first teardown. Nothing repairs it now, so
// create() verifies it and, if it is not verifiably private, turns window
// state persistence OFF for the run instead. The check reads one DACL and
// changes nothing, and it touches no child.
//
// What "private" means is the policy secure_data_directory applies, checked
// on the access control itself and not on names alone:
//   * a DACL exists (a NULL DACL grants everyone full access) and it is
//     PROTECTED (inherited ACEs from a looser parent are not mixed in);
//   * the owner is the current user, SYSTEM or Administrators (an owner can
//     always rewrite the DACL);
//   * every ACE is an ACCESS_ALLOWED ACE for the current user, SYSTEM or
//     Administrators: no other trustee and no other ACE type;
//   * the current user holds FILE_ALL_ACCESS and the ACE is inheritable by
//     files and directories, so the state file written into it stays
//     private.
// The decision is a pure function of the facts read, so it is tested on any
// host; the Win32 read is tested natively.
// ---------------------------------------------------------------------------

// FILE_ALL_ACCESS and the two inherit flags, spelled out so the evaluator
// needs no Windows header.
inline constexpr std::uint32_t kPolicyFullAccessMask = 0x001F01FFU;
inline constexpr std::uint8_t kPolicyObjectInherit = 0x01U;
inline constexpr std::uint8_t kPolicyContainerInherit = 0x02U;

struct ace_facts {
  bool allow = false;             // ACCESS_ALLOWED_ACE_TYPE
  bool trusted_trustee = false;   // current user, SYSTEM or Administrators
  bool user_trustee = false;      // the current user
  std::uint32_t mask = 0;
  std::uint8_t flags = 0;
};

struct policy_facts {
  bool query_ok = false;       // every read below succeeded
  bool dacl_present = false;   // false: a NULL DACL
  bool dacl_protected = false;
  bool owner_trusted = false;
  std::vector<ace_facts> aces;
};

enum class directory_policy_verdict : std::uint8_t {
  verified_private,
  weak,          // read fine, and the policy is not the private one
  not_verified,  // could not be read: treated the same as weak
};

[[nodiscard]] inline const char* directory_policy_verdict_name(
    directory_policy_verdict verdict) noexcept {
  switch (verdict) {
    case directory_policy_verdict::verified_private:
      return "verified_private";
    case directory_policy_verdict::weak:
      return "weak";
    case directory_policy_verdict::not_verified:
      return "not_verified";
  }
  return "unknown";
}

[[nodiscard]] inline directory_policy_verdict evaluate_directory_policy(
    const policy_facts& facts) {
  if (!facts.query_ok) {
    return directory_policy_verdict::not_verified;
  }
  if (!facts.dacl_present || !facts.dacl_protected || !facts.owner_trusted) {
    return directory_policy_verdict::weak;
  }
  bool user_has_full_inheritable_access = false;
  for (const ace_facts& ace : facts.aces) {
    if (!ace.allow || !ace.trusted_trustee) {
      return directory_policy_verdict::weak;
    }
    const auto both = static_cast<std::uint8_t>(kPolicyObjectInherit |
                                                kPolicyContainerInherit);
    if (ace.user_trustee &&
        (ace.mask & kPolicyFullAccessMask) == kPolicyFullAccessMask &&
        (ace.flags & both) == both) {
      user_has_full_inheritable_access = true;
    }
  }
  return user_has_full_inheritable_access
             ? directory_policy_verdict::verified_private
             : directory_policy_verdict::weak;
}

// Whether create() runs the check at all, and what its verdict allows. An
// EXPLICITLY supplied state_file belongs to the embedder: its permissions are
// the embedder's policy, so it is never checked here (the old recursive
// rewrite of it is gone, and the entry says so). A DERIVED one is host-managed
// and keeps persistence only when verified private. There is deliberately no
// exemption by path: a derived directory that sits under the storage root is
// checked like any other, and passes because the storage open hardened it.
[[nodiscard]] inline bool should_check_state_directory(
    bool state_file_explicit) noexcept {
  return !state_file_explicit;
}

[[nodiscard]] inline bool persistence_allowed(
    bool state_file_explicit, directory_policy_verdict verdict) noexcept {
  return state_file_explicit ||
         verdict == directory_policy_verdict::verified_private;
}

#ifdef _WIN32
namespace detail_policy {

struct local_free_guard {
  HLOCAL pointer = nullptr;
  local_free_guard() = default;
  local_free_guard(const local_free_guard&) = delete;
  local_free_guard& operator=(const local_free_guard&) = delete;
  local_free_guard(local_free_guard&&) = delete;
  local_free_guard& operator=(local_free_guard&&) = delete;
  ~local_free_guard() {
    if (pointer != nullptr) {
      ::LocalFree(pointer);
    }
  }
};

struct handle_guard {
  HANDLE handle = INVALID_HANDLE_VALUE;
  handle_guard() = default;
  handle_guard(const handle_guard&) = delete;
  handle_guard& operator=(const handle_guard&) = delete;
  handle_guard(handle_guard&&) = delete;
  handle_guard& operator=(handle_guard&&) = delete;
  ~handle_guard() {
    if (handle != INVALID_HANDLE_VALUE && handle != nullptr) {
      ::CloseHandle(handle);
    }
  }
};

// The three trustees the private policy allows, as raw SIDs.
struct trusted_sids {
  std::vector<unsigned char> user;
  std::vector<unsigned char> system;
  std::vector<unsigned char> administrators;
  bool ok = false;
};

[[nodiscard]] inline std::vector<unsigned char> well_known_sid(
    WELL_KNOWN_SID_TYPE type) {
  DWORD size = SECURITY_MAX_SID_SIZE;
  std::vector<unsigned char> sid(size);
  if (::CreateWellKnownSid(type, nullptr, sid.data(), &size) == FALSE) {
    return {};
  }
  sid.resize(size);
  return sid;
}

[[nodiscard]] inline trusted_sids load_trusted_sids() {
  trusted_sids sids;
  handle_guard token;
  if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY,
                         &token.handle) == FALSE) {
    return sids;
  }
  DWORD size = 0;
  ::GetTokenInformation(token.handle, TokenUser, nullptr, 0, &size);
  if (size == 0) {
    return sids;
  }
  std::vector<unsigned char> buffer(size);
  if (::GetTokenInformation(token.handle, TokenUser, buffer.data(), size,
                            &size) == FALSE) {
    return sids;
  }
  PSID user = reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid;
  const DWORD user_length = ::GetLengthSid(user);
  const unsigned char* user_bytes = reinterpret_cast<const unsigned char*>(user);
  sids.user.assign(user_bytes, user_bytes + user_length);
  sids.system = well_known_sid(WinLocalSystemSid);
  sids.administrators = well_known_sid(WinBuiltinAdministratorsSid);
  sids.ok = !sids.user.empty() && !sids.system.empty() &&
            !sids.administrators.empty();
  return sids;
}

[[nodiscard]] inline bool same_sid(const std::vector<unsigned char>& expected,
                                   PSID actual) {
  return actual != nullptr && !expected.empty() &&
         ::EqualSid(const_cast<unsigned char*>(expected.data()), actual) !=
             FALSE;
}

}  // namespace detail_policy

// Reads the owner and DACL of `directory` itself, through a handle opened
// WITHOUT following a reparse point and with READ_CONTROL only. Never writes.
[[nodiscard]] inline policy_facts inspect_directory_policy(
    const std::filesystem::path& directory) noexcept {
  policy_facts facts;
  try {
    using namespace detail_policy;
    const trusted_sids sids = load_trusted_sids();
    if (!sids.ok) {
      return facts;
    }
    handle_guard opened;
    opened.handle = ::CreateFileW(
        directory.c_str(), READ_CONTROL,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (opened.handle == INVALID_HANDLE_VALUE) {
      return facts;
    }
    BY_HANDLE_FILE_INFORMATION information{};
    if (::GetFileInformationByHandle(opened.handle, &information) == FALSE ||
        (information.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 ||
        (information.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
      return facts;
    }
    PSID owner = nullptr;
    PACL dacl = nullptr;
    local_free_guard descriptor;
    PSECURITY_DESCRIPTOR raw_descriptor = nullptr;
    if (::GetSecurityInfo(opened.handle, SE_FILE_OBJECT,
                          OWNER_SECURITY_INFORMATION |
                              DACL_SECURITY_INFORMATION,
                          &owner, nullptr, &dacl, nullptr,
                          &raw_descriptor) != ERROR_SUCCESS) {
      return facts;
    }
    descriptor.pointer = raw_descriptor;
    SECURITY_DESCRIPTOR_CONTROL control = 0;
    DWORD revision = 0;
    if (::GetSecurityDescriptorControl(raw_descriptor, &control, &revision) ==
        FALSE) {
      return facts;
    }
    facts.dacl_protected = (control & SE_DACL_PROTECTED) != 0;
    facts.owner_trusted = same_sid(sids.user, owner) ||
                          same_sid(sids.system, owner) ||
                          same_sid(sids.administrators, owner);
    facts.dacl_present = dacl != nullptr;
    if (dacl != nullptr) {
      for (DWORD index = 0; index < dacl->AceCount; ++index) {
        void* raw_ace = nullptr;
        if (::GetAce(dacl, index, &raw_ace) == FALSE || raw_ace == nullptr) {
          return facts;  // query_ok stays false
        }
        ace_facts ace;
        const auto* header = static_cast<const ACE_HEADER*>(raw_ace);
        ace.flags = header->AceFlags;
        if (header->AceType == ACCESS_ALLOWED_ACE_TYPE) {
          const auto* allow = static_cast<const ACCESS_ALLOWED_ACE*>(raw_ace);
          PSID trustee = reinterpret_cast<PSID>(
              const_cast<DWORD*>(&allow->SidStart));
          ace.allow = true;
          ace.mask = allow->Mask;
          ace.user_trustee = same_sid(sids.user, trustee);
          ace.trusted_trustee = ace.user_trustee ||
                                same_sid(sids.system, trustee) ||
                                same_sid(sids.administrators, trustee);
        }
        facts.aces.push_back(ace);
      }
    }
    facts.query_ok = true;
    return facts;
  } catch (...) {
    return policy_facts{};  // query_ok false: not verified
  }
}

[[nodiscard]] inline directory_policy_verdict check_existing_state_directory(
    const std::filesystem::path& directory) noexcept {
  return evaluate_directory_policy(inspect_directory_policy(directory));
}
#endif  // _WIN32

}  // namespace qcore::host::detail
