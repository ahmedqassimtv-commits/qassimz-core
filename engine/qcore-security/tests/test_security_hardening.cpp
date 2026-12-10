// qcore::security process hardening tests (Phase 05 PR 1).
// Portable path-containment and handle-wrapper tests run on both Linux and
// Windows; Win32 DACL, reparse-point/junction, 8.3 short-name, and Arabic-path
// integration tests run on Windows.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "qcore/error.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/process_hardening.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <Aclapi.h>
#endif

namespace {

using qcore::security::file_access;
using qcore::security::file_share;
using qcore::security::final_path_of_handle;
using qcore::security::is_handle_within_root;
using qcore::security::is_path_within;
using qcore::security::open_file_no_reparse;
using qcore::security::open_file_options;
using qcore::security::path_containment_query;
using qcore::security::secure_data_directory;
using qcore::security::unique_file_handle;

#ifdef _WIN32
std::filesystem::path portable_abs(const char* suffix) {
  return std::filesystem::path("C:\\qassimz_test") / suffix;
}
#else
std::filesystem::path portable_abs(const char* suffix) {
  return std::filesystem::path("/qassimz_test") / suffix;
}
#endif

TEST(SecurityHardeningTest, PathWithinAcceptsExactAndDescendant) {
  const std::filesystem::path root = portable_abs("root");
  EXPECT_TRUE(is_path_within(path_containment_query{root, root}));
  EXPECT_TRUE(
      is_path_within(path_containment_query{root, root / "child.txt"}));
  EXPECT_TRUE(is_path_within(
      path_containment_query{root, root / "a" / "b" / "file.bin"}));
}

TEST(SecurityHardeningTest, PathWithinRejectsParentTraversal) {
  const std::filesystem::path root = portable_abs("root");
  EXPECT_FALSE(is_path_within(
      path_containment_query{root, root / ".." / "outside.txt"}));
  EXPECT_FALSE(is_path_within(
      path_containment_query{root, root / "sub" / ".." / "inside.txt"}));
  EXPECT_FALSE(is_path_within(
      path_containment_query{root / "sub" / "..", root / "child.txt"}));
}

TEST(SecurityHardeningTest, PathWithinRejectsSiblingPrefix) {
  const std::filesystem::path root = portable_abs("root");
  const std::filesystem::path sibling = portable_abs("root2") / "file.txt";
  EXPECT_FALSE(is_path_within(path_containment_query{root, sibling}));
}

TEST(SecurityHardeningTest, PathWithinRejectsRelativeAndEmptyPaths) {
  const std::filesystem::path root = portable_abs("root");
  EXPECT_FALSE(is_path_within(path_containment_query{{}, root / "a"}));
  EXPECT_FALSE(is_path_within(path_containment_query{root, {}}));
  EXPECT_FALSE(
      is_path_within(path_containment_query{"relative/root", "relative/root/a"}));
  EXPECT_FALSE(is_path_within(path_containment_query{root, "child.txt"}));
}

TEST(SecurityHardeningTest, PathWithinHandlesArabicSegments) {
  // Same names on both platforms, built natively: wide literals
  // on Windows (path::value_type is wchar_t); UTF-8 on POSIX,
  // where constructing a path from wchar_t goes through codecvt
  // and throws on libstdc++ 11 (F-02).
#ifdef _WIN32
  const std::filesystem::path arabic_dir(
      L"\u0627\u0644\u0627\u062E\u062A\u0628\u0627\u0631");
  const std::filesystem::path arabic_file(
      L"\u0645\u0644\u0641_\u0627\u0644\u0628\u064A\u0627\u0646\u0627\u062A.txt");
#else
  const std::filesystem::path arabic_dir(std::u8string(
      u8"\u0627\u0644\u0627\u062E\u062A\u0628\u0627\u0631"));
  const std::filesystem::path arabic_file(std::u8string(
      u8"\u0645\u0644\u0641_\u0627\u0644\u0628\u064A\u0627\u0646\u0627\u062A.txt"));
#endif
  const std::filesystem::path root = portable_abs("root") / arabic_dir;
  EXPECT_TRUE(
      is_path_within(path_containment_query{root, root / arabic_file}));
  EXPECT_FALSE(is_path_within(
      path_containment_query{root, portable_abs("root") / arabic_file}));
}

// SEC-04 (defect sweep Commit 4): candidate == root is WITHIN
// (within-or-equal containment), including under spelling variants
// that normalize to the same components; a strict parent is not.
TEST(SecurityHardeningTest, PathContainmentEdgeCases) {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() / "qassimz-edge-root";
  EXPECT_TRUE(is_path_within(path_containment_query{root, root}));
  EXPECT_TRUE(
      is_path_within(path_containment_query{root, root / "child"}));
  EXPECT_FALSE(is_path_within(
      path_containment_query{root / "child", root}));
  EXPECT_FALSE(is_path_within(path_containment_query{
      root, root.parent_path()}));
  // A trailing separator does not change equality.
  EXPECT_TRUE(is_path_within(
      path_containment_query{root, root / ""}));
}

TEST(SecurityHardeningTest, UniqueFileHandleEmptyAndMoveSemantics) {
  unique_file_handle empty;
  EXPECT_FALSE(static_cast<bool>(empty));
  EXPECT_EQ(empty.native_handle(), nullptr);
  EXPECT_EQ(empty.release(), nullptr);

  unique_file_handle moved(std::move(empty));
  EXPECT_FALSE(static_cast<bool>(moved));
  moved.reset();
  EXPECT_FALSE(static_cast<bool>(moved));
}

#ifdef _WIN32

struct local_free_guard {
  void* ptr = nullptr;
  local_free_guard() noexcept = default;
  ~local_free_guard() noexcept {
    if (ptr != nullptr) {
      static_cast<void>(::LocalFree(ptr));
      ptr = nullptr;
    }
  }
  local_free_guard(const local_free_guard&) = delete;
  local_free_guard& operator=(const local_free_guard&) = delete;
  local_free_guard(local_free_guard&&) = delete;
  local_free_guard& operator=(local_free_guard&&) = delete;
};

struct temp_test_dir {
  std::filesystem::path path;

  explicit temp_test_dir(const wchar_t* tag) {
    const std::filesystem::path base = std::filesystem::temp_directory_path();
    path = base / (std::wstring(L"qassimz-sec-test-") +
                   std::to_wstring(::GetCurrentProcessId()) + L"-" + tag);
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    std::filesystem::create_directories(path, ec);
  }

  ~temp_test_dir() noexcept {
    try {
      std::error_code ec;
      std::filesystem::remove_all(path, ec);
    } catch (...) {
      std::fprintf(stderr, "temp_test_dir: cleanup threw an exception\n");
    }
  }

  temp_test_dir(const temp_test_dir&) = delete;
  temp_test_dir& operator=(const temp_test_dir&) = delete;
  temp_test_dir(temp_test_dir&&) = delete;
  temp_test_dir& operator=(temp_test_dir&&) = delete;
};

struct sid_guard {
  PSID sid = nullptr;
  sid_guard() noexcept = default;
  ~sid_guard() noexcept {
    if (sid != nullptr) {
      static_cast<void>(::FreeSid(sid));
      sid = nullptr;
    }
  }
  sid_guard(const sid_guard&) = delete;
  sid_guard& operator=(const sid_guard&) = delete;
  sid_guard(sid_guard&&) = delete;
  sid_guard& operator=(sid_guard&&) = delete;
};

bool get_current_user_sid(std::vector<std::uint8_t>& sid_out) {
  HANDLE raw_token = nullptr;
  if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &raw_token) ==
      FALSE) {
    return false;
  }
  unique_file_handle token(raw_token);
  DWORD size = 0;
  static_cast<void>(::GetTokenInformation(token.native_handle(), TokenUser,
                                          nullptr, 0, &size));
  if (::GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0) {
    return false;
  }
  std::vector<std::uint8_t> buffer(static_cast<std::size_t>(size));
  if (::GetTokenInformation(token.native_handle(), TokenUser, buffer.data(),
                            size, &size) == FALSE) {
    return false;
  }
  const auto* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());
  const DWORD sid_len = ::GetLengthSid(user->User.Sid);
  sid_out.resize(static_cast<std::size_t>(sid_len));
  return ::CopySid(sid_len, sid_out.data(), user->User.Sid) != FALSE;
}

void assert_dacl_is_protected_current_user_only(
    const std::filesystem::path& dir, const bool is_directory = true) {
  std::vector<std::uint8_t> expected_user_sid;
  ASSERT_TRUE(get_current_user_sid(expected_user_sid));

  SID_IDENTIFIER_AUTHORITY nt_authority = SECURITY_NT_AUTHORITY;
  sid_guard system_sid;
  ASSERT_NE(::AllocateAndInitializeSid(&nt_authority, 1,
                                       SECURITY_LOCAL_SYSTEM_RID, 0, 0, 0, 0, 0,
                                       0, 0, &system_sid.sid),
            FALSE);
  sid_guard admins_sid;
  ASSERT_NE(::AllocateAndInitializeSid(&nt_authority, 2,
                                       SECURITY_BUILTIN_DOMAIN_RID,
                                       DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0,
                                       0, &admins_sid.sid),
            FALSE);

  PACL dacl = nullptr;
  PSECURITY_DESCRIPTOR raw_sd = nullptr;
  const DWORD status = ::GetNamedSecurityInfoW(
      dir.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
      &dacl, nullptr, &raw_sd);
  ASSERT_EQ(status, static_cast<DWORD>(ERROR_SUCCESS));
  local_free_guard sd_guard;
  sd_guard.ptr = raw_sd;
  ASSERT_NE(dacl, nullptr);

  SECURITY_DESCRIPTOR_CONTROL control = 0;
  DWORD revision = 0;
  ASSERT_NE(::GetSecurityDescriptorControl(raw_sd, &control, &revision), FALSE);
  EXPECT_NE(control & SE_DACL_PROTECTED, 0);

  ACL_SIZE_INFORMATION acl_info{};
  ASSERT_NE(::GetAclInformation(dacl, &acl_info, sizeof(acl_info),
                                AclSizeInformation),
            FALSE);
  ASSERT_GE(acl_info.AceCount, 1U);

  bool saw_user = false;
  bool saw_system = false;
  bool saw_admins = false;
  for (DWORD i = 0; i < acl_info.AceCount; ++i) {
    LPVOID ace_ptr = nullptr;
    ASSERT_NE(::GetAce(dacl, i, &ace_ptr), FALSE);
    const auto* ace_header = static_cast<const ACE_HEADER*>(ace_ptr);
    EXPECT_EQ(ace_header->AceType, ACCESS_ALLOWED_ACE_TYPE);
    if (is_directory) {
      EXPECT_NE(ace_header->AceFlags & OBJECT_INHERIT_ACE, 0);
      EXPECT_NE(ace_header->AceFlags & CONTAINER_INHERIT_ACE, 0);
    } else {
      // Win32 SetSecurityInfo on a non-container file strips inherit
      // flags (both CONTAINER_INHERIT_ACE and OBJECT_INHERIT_ACE)
      // because leaf files have no children to inherit ACEs.
      EXPECT_EQ(ace_header->AceFlags & CONTAINER_INHERIT_ACE, 0);
    }

    auto* allowed_ace = static_cast<ACCESS_ALLOWED_ACE*>(ace_ptr);
    // TST-02: the granted mask is part of the contract — a silently
    // reduced mask (e.g. GENERIC_READ) must fail this test, not pass
    // on SID/flag checks alone.
    EXPECT_EQ(allowed_ace->Mask, static_cast<ACCESS_MASK>(FILE_ALL_ACCESS));
    PSID ace_sid = &allowed_ace->SidStart;
    const bool is_user = ::EqualSid(ace_sid, expected_user_sid.data()) != FALSE;
    const bool is_system = ::EqualSid(ace_sid, system_sid.sid) != FALSE;
    const bool is_admins = ::EqualSid(ace_sid, admins_sid.sid) != FALSE;
    EXPECT_TRUE(is_user || is_system || is_admins)
        << "unexpected SID present in protected data-directory DACL";
    saw_user = saw_user || is_user;
    saw_system = saw_system || is_system;
    saw_admins = saw_admins || is_admins;
  }

  EXPECT_TRUE(saw_user);
  EXPECT_TRUE(saw_system);
  EXPECT_TRUE(saw_admins);
}

bool create_ntfs_junction(const std::filesystem::path& link_path,
                          const std::filesystem::path& target_path) {
  wchar_t sys_dir[MAX_PATH];
  const UINT sys_len = ::GetSystemDirectoryW(sys_dir, MAX_PATH);
  if (sys_len == 0 || sys_len >= MAX_PATH) {
    return false;
  }
  const std::wstring cmd_exe = std::wstring(sys_dir, sys_len) + L"\\cmd.exe";
  std::wstring command_line = L"\"" + cmd_exe + L"\" /c mklink /J \"" +
                              link_path.native() + L"\" \"" +
                              target_path.native() + L"\"";

  STARTUPINFOW si{};
  si.cb = sizeof(si);
  PROCESS_INFORMATION pi{};
  const BOOL started = ::CreateProcessW(
      cmd_exe.c_str(), command_line.data(), nullptr, nullptr, FALSE,
      CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
  if (started == FALSE) {
    return false;
  }
  unique_file_handle process_handle(pi.hProcess);
  unique_file_handle thread_handle(pi.hThread);
  if (::WaitForSingleObject(process_handle.native_handle(), 10000) !=
      WAIT_OBJECT_0) {
    return false;
  }
  DWORD exit_code = 1;
  if (::GetExitCodeProcess(process_handle.native_handle(), &exit_code) ==
      FALSE) {
    return false;
  }
  return exit_code == 0;
}

TEST(SecurityHardeningTest, Win32PathWithinNormalizesExtendedPrefixAndCase) {
  EXPECT_TRUE(is_path_within(path_containment_query{
      std::filesystem::path(L"\\\\?\\C:\\QassimzRoot"),
      std::filesystem::path(L"c:\\qassimzroot\\Sub\\File.txt"),
  }));
  EXPECT_TRUE(is_path_within(path_containment_query{
      std::filesystem::path(L"C:\\QassimzRoot"),
      std::filesystem::path(L"\\\\?\\C:\\QASSIMZROOT\\child.dat"),
  }));
  EXPECT_FALSE(is_path_within(path_containment_query{
      std::filesystem::path(L"\\\\?\\C:\\QassimzRoot"),
      std::filesystem::path(L"\\\\?\\C:\\QassimzRoot2\\child.dat"),
  }));
}

TEST(SecurityHardeningTest,
     SecureDataDirectoryAppliesProtectedCurrentUserOnlyDacl) {
  temp_test_dir scratch(L"dacl");
  const std::filesystem::path secured = scratch.path / L"data" / L"nested";

  const qcore::result<void> res = secure_data_directory(secured);
  ASSERT_TRUE(res.has_value()) << res.error().to_string();
  ASSERT_TRUE(std::filesystem::is_directory(secured));

  assert_dacl_is_protected_current_user_only(secured);
}

TEST(SecurityHardeningTest, SecureDataDirectoryReSecuresExistingWeakDacl) {
  temp_test_dir scratch(L"resecure");
  const std::filesystem::path dir = scratch.path / L"weak";
  std::error_code ec;
  ASSERT_TRUE(std::filesystem::create_directories(dir, ec));

  // Grant Everyone read access to simulate a pre-existing weak DACL.
  SID_IDENTIFIER_AUTHORITY world_auth = SECURITY_WORLD_SID_AUTHORITY;
  sid_guard world_sid;
  ASSERT_NE(::AllocateAndInitializeSid(&world_auth, 1, SECURITY_WORLD_RID, 0,
                                       0, 0, 0, 0, 0, 0, &world_sid.sid),
            FALSE);

  EXPLICIT_ACCESSW weak_ace{};
  weak_ace.grfAccessPermissions = GENERIC_READ;
  weak_ace.grfAccessMode = GRANT_ACCESS;
  weak_ace.grfInheritance = NO_INHERITANCE;
  weak_ace.Trustee.TrusteeForm = TRUSTEE_IS_SID;
  weak_ace.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
  weak_ace.Trustee.ptstrName = static_cast<LPWSTR>(world_sid.sid);

  PACL existing_dacl = nullptr;
  PSECURITY_DESCRIPTOR raw_sd = nullptr;
  ASSERT_EQ(::GetNamedSecurityInfoW(dir.c_str(), SE_FILE_OBJECT,
                                    DACL_SECURITY_INFORMATION, nullptr, nullptr,
                                    &existing_dacl, nullptr, &raw_sd),
            static_cast<DWORD>(ERROR_SUCCESS));
  local_free_guard sd_guard;
  sd_guard.ptr = raw_sd;

  PACL weak_dacl = nullptr;
  const DWORD merge_status =
      ::SetEntriesInAclW(1, &weak_ace, existing_dacl, &weak_dacl);
  ASSERT_EQ(merge_status, static_cast<DWORD>(ERROR_SUCCESS));
  local_free_guard weak_acl_guard;
  weak_acl_guard.ptr = weak_dacl;

  std::wstring mutable_dir = dir.native();
  ASSERT_EQ(::SetNamedSecurityInfoW(mutable_dir.data(), SE_FILE_OBJECT,
                                    DACL_SECURITY_INFORMATION, nullptr, nullptr,
                                    weak_dacl, nullptr),
            static_cast<DWORD>(ERROR_SUCCESS));

  const qcore::result<void> res = secure_data_directory(dir);
  ASSERT_TRUE(res.has_value()) << res.error().to_string();
  assert_dacl_is_protected_current_user_only(dir);
}

TEST(SecurityHardeningTest, SecureDataDirectoryReappliesDaclToChildren) {
  temp_test_dir scratch(L"qcore-data-dir-children-");
  const auto dir = scratch.path / "data";
  const auto subdir = dir / "nested";
  ASSERT_TRUE(std::filesystem::create_directories(subdir));
  const auto child_file = subdir / "secret.txt";
  {
    std::ofstream out(child_file);
    ASSERT_TRUE(out.is_open());
    out << "secret";
  }
  const auto grant_everyone_read = [](const std::filesystem::path& path) {
    SID_IDENTIFIER_AUTHORITY world_authority = SECURITY_WORLD_SID_AUTHORITY;
    sid_guard everyone_sid;
    ASSERT_NE(::AllocateAndInitializeSid(&world_authority, 1,
                                         SECURITY_WORLD_RID, 0, 0, 0, 0, 0, 0,
                                         0, &everyone_sid.sid),
              FALSE);
    PSECURITY_DESCRIPTOR old_sd = nullptr;
    PACL old_dacl = nullptr;
    ASSERT_EQ(::GetNamedSecurityInfoW(
                  path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                  nullptr, nullptr, &old_dacl, nullptr, &old_sd),
              static_cast<DWORD>(ERROR_SUCCESS));
    local_free_guard sd_guard;
    sd_guard.ptr = old_sd;
    EXPLICIT_ACCESS_W ea{};
    ea.grfAccessPermissions = FILE_GENERIC_READ;
    ea.grfAccessMode = GRANT_ACCESS;
    ea.grfInheritance = NO_INHERITANCE;
    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
    ea.Trustee.ptstrName = static_cast<LPWSTR>(everyone_sid.sid);
    PACL merged = nullptr;
    ASSERT_EQ(::SetEntriesInAclW(1, &ea, old_dacl, &merged),
              static_cast<DWORD>(ERROR_SUCCESS));
    local_free_guard merged_guard;
    merged_guard.ptr = merged;
    std::wstring writable_path = path.wstring();
    ASSERT_EQ(::SetNamedSecurityInfoW(
                  writable_path.data(), SE_FILE_OBJECT,
                  DACL_SECURITY_INFORMATION, nullptr, nullptr, merged,
                  nullptr),
              static_cast<DWORD>(ERROR_SUCCESS));
  };
  grant_everyone_read(subdir);
  grant_everyone_read(child_file);
  ASSERT_TRUE(secure_data_directory(dir).has_value());
  assert_dacl_is_protected_current_user_only(dir);
  assert_dacl_is_protected_current_user_only(subdir);
  assert_dacl_is_protected_current_user_only(child_file,
                                             /*is_directory=*/false);
}

// REG-198: a child of a secured directory inherits the protected ACEs. The
// child's own DACL is not SE_DACL_PROTECTED — it is auto-inherited — so this
// checks the ACEs, their masks, their trustee set and their inherited flag,
// and deliberately makes no claim about SE_DACL_PROTECTED. It says nothing
// about objects whose creator supplied its own DACL: those do not inherit,
// and that case is out of scope here on purpose.
void assert_dacl_is_inherited_from_secured_parent(
    const std::filesystem::path& path, const bool is_directory = false) {
  std::vector<std::uint8_t> expected_user_sid;
  ASSERT_TRUE(get_current_user_sid(expected_user_sid));

  SID_IDENTIFIER_AUTHORITY nt_authority = SECURITY_NT_AUTHORITY;
  sid_guard system_sid;
  ASSERT_NE(::AllocateAndInitializeSid(&nt_authority, 1,
                                       SECURITY_LOCAL_SYSTEM_RID, 0, 0, 0, 0, 0,
                                       0, 0, &system_sid.sid),
            FALSE);
  sid_guard admins_sid;
  ASSERT_NE(::AllocateAndInitializeSid(&nt_authority, 2,
                                       SECURITY_BUILTIN_DOMAIN_RID,
                                       DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0,
                                       0, &admins_sid.sid),
            FALSE);

  PACL dacl = nullptr;
  PSECURITY_DESCRIPTOR raw_sd = nullptr;
  const DWORD status = ::GetNamedSecurityInfoW(
      path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
      &dacl, nullptr, &raw_sd);
  ASSERT_EQ(status, static_cast<DWORD>(ERROR_SUCCESS));
  local_free_guard sd_guard;
  sd_guard.ptr = raw_sd;
  ASSERT_NE(dacl, nullptr);

  ACL_SIZE_INFORMATION acl_info{};
  ASSERT_NE(::GetAclInformation(dacl, &acl_info, sizeof(acl_info),
                                AclSizeInformation),
            FALSE);
  ASSERT_GE(acl_info.AceCount, 1U);

  bool saw_user = false;
  bool saw_system = false;
  bool saw_admins = false;
  for (DWORD i = 0; i < acl_info.AceCount; ++i) {
    LPVOID ace_ptr = nullptr;
    ASSERT_NE(::GetAce(dacl, i, &ace_ptr), FALSE);
    const auto* ace_header = static_cast<const ACE_HEADER*>(ace_ptr);
    EXPECT_EQ(ace_header->AceType, ACCESS_ALLOWED_ACE_TYPE);
    // The ACE came from the parent, not from this object's own security
    // descriptor. Without this flag the DACL was set explicitly somewhere.
    EXPECT_NE(ace_header->AceFlags & INHERITED_ACE, 0);
    if (!is_directory) {
      EXPECT_EQ(ace_header->AceFlags & CONTAINER_INHERIT_ACE, 0);
    }

    auto* allowed_ace = static_cast<ACCESS_ALLOWED_ACE*>(ace_ptr);
    EXPECT_EQ(allowed_ace->Mask, static_cast<ACCESS_MASK>(FILE_ALL_ACCESS));
    PSID ace_sid = &allowed_ace->SidStart;
    const bool is_user = ::EqualSid(ace_sid, expected_user_sid.data()) != FALSE;
    const bool is_system = ::EqualSid(ace_sid, system_sid.sid) != FALSE;
    const bool is_admins = ::EqualSid(ace_sid, admins_sid.sid) != FALSE;
    EXPECT_TRUE(is_user || is_system || is_admins)
        << "unexpected SID inherited by a child of a secured directory";
    saw_user = saw_user || is_user;
    saw_system = saw_system || is_system;
    saw_admins = saw_admins || is_admins;
  }

  EXPECT_TRUE(saw_user);
  EXPECT_TRUE(saw_system);
  EXPECT_TRUE(saw_admins);
}

TEST(SecurityHardeningTest, SecureDataDirectoryIsInheritedByChildrenCreatedAfter) {
  // REG-198: the window-state save no longer re-secures the subtree on every
  // save, so the protection of everything created under a secured directory
  // rests on inheritance alone. That property had never been asserted. This
  // creates the objects after secure_data_directory() and checks the DACLs
  // they ended up with.
  temp_test_dir scratch(L"qcore-data-dir-inherit-");
  const std::filesystem::path dir = scratch.path / "data";
  ASSERT_TRUE(secure_data_directory(dir).has_value());

  const std::filesystem::path child_file = dir / "child.txt";
  {
    std::ofstream out(child_file);
    ASSERT_TRUE(out.is_open());
    out << "inherited";
  }
  const std::filesystem::path subdir = dir / "sub";
  std::error_code create_error;
  ASSERT_TRUE(std::filesystem::create_directory(subdir, create_error));
  const std::filesystem::path grandchild_file = subdir / "leaf.txt";
  {
    std::ofstream out(grandchild_file);
    ASSERT_TRUE(out.is_open());
    out << "inherited";
  }

  assert_dacl_is_inherited_from_secured_parent(child_file);
  assert_dacl_is_inherited_from_secured_parent(subdir, /*is_directory=*/true);
  assert_dacl_is_inherited_from_secured_parent(grandchild_file);
}

// REG-198: the measurement behind the register entry's argument, for a real
// machine rather than a paragraph. Point QASSIMZ_PROFILE_AUDIT_DIR at a
// populated profile (for example %LOCALAPPDATA%\QASSIMZ.Host\host\WebView2
// after a session) and this walks every object under it and lists the ones
// whose DACL does not carry the protected ACEs as inherited ACEs. Those are
// the objects a creator made with its own security descriptor: the case
// REG-198 does not cover, because such an object does not inherit and the walk
// used to overwrite it on every teardown.
//
// Not part of CI and not a product feature: it skips unless the variable is
// set. A failure here is a finding to read, not a build break.
bool has_inherited_protected_ace(const std::filesystem::path& path) {
  std::vector<std::uint8_t> expected_user_sid;
  if (!get_current_user_sid(expected_user_sid)) {
    return false;
  }
  PACL dacl = nullptr;
  PSECURITY_DESCRIPTOR raw_sd = nullptr;
  if (::GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT,
                              DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl,
                              nullptr, &raw_sd) != ERROR_SUCCESS) {
    return false;  // unreadable is itself worth listing
  }
  local_free_guard sd_guard;
  sd_guard.ptr = raw_sd;
  if (dacl == nullptr) {
    return false;  // a NULL DACL grants everyone: list it
  }
  ACL_SIZE_INFORMATION acl_info{};
  if (::GetAclInformation(dacl, &acl_info, sizeof(acl_info),
                          AclSizeInformation) == FALSE) {
    return false;
  }
  for (DWORD i = 0; i < acl_info.AceCount; ++i) {
    LPVOID ace_ptr = nullptr;
    if (::GetAce(dacl, i, &ace_ptr) == FALSE) {
      continue;
    }
    const auto* ace_header = static_cast<const ACE_HEADER*>(ace_ptr);
    if (ace_header->AceType != ACCESS_ALLOWED_ACE_TYPE) {
      continue;
    }
    if ((ace_header->AceFlags & INHERITED_ACE) == 0) {
      continue;
    }
    const auto* allowed_ace = static_cast<const ACCESS_ALLOWED_ACE*>(ace_ptr);
    if (allowed_ace->Mask != static_cast<ACCESS_MASK>(FILE_ALL_ACCESS)) {
      continue;
    }
    auto* ace_sid = reinterpret_cast<PSID>(
        const_cast<DWORD*>(&allowed_ace->SidStart));
    if (::EqualSid(ace_sid, expected_user_sid.data()) != FALSE) {
      return true;
    }
  }
  return false;
}

TEST(SecurityHardeningTest, SecureDataDirectoryProfileInheritanceAudit) {
  const char* audit_dir = std::getenv("QASSIMZ_PROFILE_AUDIT_DIR");
  if (audit_dir == nullptr || *audit_dir == '\0') {
    GTEST_SKIP() << "set QASSIMZ_PROFILE_AUDIT_DIR to a populated profile to run";
  }
  const std::filesystem::path root(audit_dir);
  std::error_code ec;
  ASSERT_TRUE(std::filesystem::is_directory(root, ec))
      << "QASSIMZ_PROFILE_AUDIT_DIR is not a directory";

  std::vector<std::string> offenders;
  std::size_t scanned = 0;
  std::filesystem::recursive_directory_iterator it(
      root, std::filesystem::directory_options::skip_permission_denied, ec);
  const std::filesystem::recursive_directory_iterator end;
  while (it != end) {
    const std::filesystem::path entry_path = it->path();
    std::error_code entry_ec;
    if (it->is_symlink(entry_ec)) {
      it.disable_recursion_pending();
    } else {
      ++scanned;
      if (!has_inherited_protected_ace(entry_path)) {
        offenders.push_back(entry_path.string());
      }
    }
    it.increment(ec);
    if (ec) {
      ec.clear();  // skip what cannot be enumerated rather than aborting
    }
  }

  std::cout << "profile inheritance audit: scanned " << scanned
            << " objects under " << root.string() << ", " << offenders.size()
            << " without an inherited protected ACE\n";
  for (std::size_t i = 0; i < offenders.size() && i < 50; ++i) {
    std::cout << "  " << offenders[i] << "\n";
  }
  if (offenders.size() > 50) {
    std::cout << "  ... " << (offenders.size() - 50) << " more\n";
  }
  EXPECT_TRUE(offenders.empty())
      << "objects whose DACL does not carry the protected ACEs as inherited "
         "ACEs: those are the ones REG-198 does not cover";
}


TEST(SecurityHardeningTest, SecureDataDirectoryUncAncestorPath) {
  // UNC paths start with a root name (\\server\share) that has no
  // root directory of its own: ancestor verification must skip that
  // bare prefix and continue into the share root (\\server\share\).
  // Targeting a real loopback admin share (\\127.0.0.1\<drive>$) with
  // a regular-file ancestor proves the skip ran:
  //   - with the has_root_directory() skip, the walk skips the bare
  //     \\127.0.0.1\<drive>$ prefix, opens the share and scratch
  //     ancestors, and fails at `blocker_file` with kInvalidArgument;
  //   - without the skip, CreateFileW on bare \\127.0.0.1\<drive>$
  //     fails immediately with ERROR_BAD_PATHNAME -> kIoError.
  temp_test_dir scratch(L"qcore-unc-ancestor-");
  const auto blocker_file = scratch.path / "blocker_file";
  {
    std::ofstream out(blocker_file);
    ASSERT_TRUE(out.is_open());
    out << "not a directory";
  }
  const std::wstring root_name = scratch.path.root_name().wstring();
  ASSERT_GE(root_name.size(), 2U);
  ASSERT_EQ(root_name[1], L':');
  const std::wstring admin_share =
      L"\\\\127.0.0.1\\" + std::wstring(1, root_name[0]) + L"$\\";
  const std::filesystem::path unc_path =
      std::filesystem::path(admin_share) / scratch.path.relative_path() /
      "blocker_file" / "data";
  const auto secured = secure_data_directory(unc_path);
  ASSERT_FALSE(secured.has_value());
  EXPECT_EQ(secured.error().code, qcore::errors::kInvalidArgument)
      << secured.error().to_string();
}

TEST(SecurityHardeningTest, SecureDataDirectoryRefusesReparseChild) {
  temp_test_dir scratch(L"qcore-data-dir-reparse-child-");
  const auto dir = scratch.path / "data";
  const auto outside = scratch.path / "outside";
  ASSERT_TRUE(std::filesystem::create_directories(dir));
  ASSERT_TRUE(std::filesystem::create_directories(outside));
  const auto junction = dir / "link";
  ASSERT_TRUE(create_ntfs_junction(junction, outside));
  const auto secured = secure_data_directory(dir);
  ASSERT_FALSE(secured.has_value());
  EXPECT_EQ(secured.error().code,
            qcore::security::errors::kSecurityReparsePointRejected);
}

TEST(SecurityHardeningTest, SecureDataDirectoryArabicPathWorksEndToEnd) {
  temp_test_dir scratch(L"arabic");
  const std::filesystem::path arabic_root =
      scratch.path /
      std::filesystem::path(L"\u0627\u0644\u0627\u062E\u062A\u0628\u0627\u0631");
  const qcore::result<void> secured = secure_data_directory(arabic_root);
  ASSERT_TRUE(secured.has_value()) << secured.error().to_string();
  assert_dacl_is_protected_current_user_only(arabic_root);

  const std::filesystem::path arabic_file =
      arabic_root / std::filesystem::path(L"\u0645\u0644\u0641.txt");
  {
    std::ofstream out(arabic_file, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.good());
    out << "arabic-payload";
  }

  auto opened = open_file_no_reparse(
      arabic_file, open_file_options{file_access::read, file_share::read});
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  const unique_file_handle handle = std::move(opened).take_value();

  const auto within = is_handle_within_root(arabic_root, handle);
  ASSERT_TRUE(within.has_value()) << within.error().to_string();
  EXPECT_TRUE(within.value());
}

TEST(SecurityHardeningTest,
     OpenFileNoReparseRejectsJunctionAndDetectsParentJunctionEscape) {
  temp_test_dir scratch(L"junction");
  const std::filesystem::path root = scratch.path / L"root";
  const std::filesystem::path outside = scratch.path / L"outside";
  std::error_code ec;
  ASSERT_TRUE(std::filesystem::create_directories(root, ec));
  ASSERT_TRUE(std::filesystem::create_directories(outside, ec));

  const std::filesystem::path outside_file = outside / L"secret.txt";
  {
    std::ofstream out(outside_file, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.good());
    out << "outside-secret";
  }

  const std::filesystem::path junction = root / L"escape_link";
  ASSERT_TRUE(create_ntfs_junction(junction, outside));

  // Direct open of the junction itself fails with kSecurityReparsePointRejected.
  const auto direct_open = open_file_no_reparse(junction);
  ASSERT_FALSE(direct_open.has_value());
  EXPECT_EQ(direct_open.error().code,
            qcore::security::errors::kSecurityReparsePointRejected);

  // Attempting to secure a junction as a data directory is also rejected.
  const auto secure_junction = secure_data_directory(junction);
  ASSERT_FALSE(secure_junction.has_value());
  EXPECT_EQ(secure_junction.error().code,
            qcore::security::errors::kSecurityReparsePointRejected);

  // Opening a regular file through a parent junction is rejected before the
  // open, so the path cannot be redirected outside `root`.
  auto leaf_open = open_file_no_reparse(junction / L"secret.txt");
  ASSERT_FALSE(leaf_open.has_value());
  EXPECT_EQ(leaf_open.error().code,
            qcore::security::errors::kSecurityReparsePointRejected);
}

TEST(SecurityHardeningTest, FinalPathOfHandleHandlesShortNameAlias) {
  temp_test_dir scratch(L"short83");
  const std::filesystem::path root = scratch.path / L"root";
  std::error_code ec;
  ASSERT_TRUE(std::filesystem::create_directories(root, ec));

  const std::filesystem::path long_file =
      root / L"very_long_filename_for_short_alias_resolution.txt";
  {
    std::ofstream out(long_file, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.good());
    out << "payload";
  }

  // Query 8.3 short alias if enabled on the test volume; falls back cleanly to
  // the original path on volumes where 8.3 generation is disabled.
  std::filesystem::path open_target = long_file;
  const DWORD needed =
      ::GetShortPathNameW(long_file.c_str(), nullptr, 0);
  if (needed > 0) {
    std::wstring short_buf(static_cast<std::size_t>(needed), L'\0');
    const DWORD written =
        ::GetShortPathNameW(long_file.c_str(), short_buf.data(), needed);
    if (written > 0 && written < needed) {
      short_buf.resize(static_cast<std::size_t>(written));
      open_target = std::filesystem::path(std::move(short_buf));
    }
  }

  auto opened = open_file_no_reparse(open_target);
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  const unique_file_handle handle = std::move(opened).take_value();

  const auto canonical = final_path_of_handle(handle);
  ASSERT_TRUE(canonical.has_value()) << canonical.error().to_string();
  EXPECT_EQ(canonical.value().filename(), long_file.filename());

  const auto within = is_handle_within_root(root, handle);
  ASSERT_TRUE(within.has_value()) << within.error().to_string();
  EXPECT_TRUE(within.value());
}

TEST(SecurityHardeningTest,
     OpenFileNoReparseRejectsDirectoryAndMissingFile) {
  temp_test_dir scratch(L"edge");
  const auto dir_open = open_file_no_reparse(scratch.path);
  ASSERT_FALSE(dir_open.has_value());
  EXPECT_EQ(dir_open.error().code, qcore::errors::kInvalidArgument);

  const auto missing_open =
      open_file_no_reparse(scratch.path / L"does_not_exist.txt");
  ASSERT_FALSE(missing_open.has_value());
  EXPECT_EQ(missing_open.error().code, qcore::errors::kNotFound);
}

// SEC-04 (Windows): the DOS device prefix is rejected, never
// normalized into an accepted drive path; extended-prefix equality
// still counts as within.
TEST(SecurityHardeningTest, PathContainmentRejectsDevicePrefix) {
  EXPECT_FALSE(is_path_within(path_containment_query{
      std::filesystem::path(L"C:\\QassimzRoot"),
      std::filesystem::path(L"\\\\.\\C:\\QassimzRoot\\child.dat"),
  }));
  EXPECT_FALSE(is_path_within(path_containment_query{
      std::filesystem::path(L"\\\\.\\C:\\QassimzRoot"),
      std::filesystem::path(L"C:\\QassimzRoot\\child.dat"),
  }));
  EXPECT_TRUE(is_path_within(path_containment_query{
      std::filesystem::path(L"\\\\?\\C:\\QassimzRoot"),
      std::filesystem::path(L"C:\\qassimzroot"),
  }));
}

// SEC-01 (defect sweep Commit 4): a junction in a PARENT component
// must reject both secure_data_directory and open_file_no_reparse —
// pre-fix, only the final component was checked and the open was
// silently redirected into the junction target.
TEST(SecurityHardeningTest, SecureDirRejectsParentJunction) {
  temp_test_dir scratch(L"parent-junction");
  const std::filesystem::path target = scratch.path / L"target";
  const std::filesystem::path link = scratch.path / L"link";
  std::error_code ec;
  ASSERT_TRUE(std::filesystem::create_directories(target, ec));
  {
    std::ofstream out(target / L"secret.txt", std::ios::binary);
    ASSERT_TRUE(out.good());
    out << "payload";
  }
  ASSERT_TRUE(create_ntfs_junction(link, target));

  const auto secured = secure_data_directory(link / L"data");
  ASSERT_FALSE(secured.has_value());
  EXPECT_EQ(secured.error().code,
            qcore::security::errors::kSecurityReparsePointRejected);
  // Nothing was created inside the junction target.
  EXPECT_FALSE(std::filesystem::exists(target / L"data"));

  const auto opened = open_file_no_reparse(link / L"secret.txt");
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code,
            qcore::security::errors::kSecurityReparsePointRejected);

  // Directory symlink variant when the platform allows creating one
  // (developer mode / privilege); the junction assertions above are
  // the binding coverage either way — no skip.
  const std::filesystem::path sym = scratch.path / L"symlink";
  if (::CreateSymbolicLinkW(sym.c_str(), target.c_str(),
                            SYMBOLIC_LINK_FLAG_DIRECTORY) != FALSE) {
    const auto sym_opened = open_file_no_reparse(sym / L"secret.txt");
    ASSERT_FALSE(sym_opened.has_value());
    EXPECT_EQ(sym_opened.error().code,
              qcore::security::errors::kSecurityReparsePointRejected);
  }
}

// SEC-03: a sharing violation is distinguished from access denied
// and from a reparse rejection.
TEST(SecurityHardeningTest, OpenNoReparseDistinguishesSharingViolation) {
  temp_test_dir scratch(L"sharing");
  const std::filesystem::path file = scratch.path / L"held.txt";
  {
    std::ofstream out(file, std::ios::binary);
    ASSERT_TRUE(out.good());
    out << "payload";
  }
  // Hold the file with NO sharing: any second open must fail with
  // ERROR_SHARING_VIOLATION.
  HANDLE raw = ::CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  ASSERT_NE(raw, INVALID_HANDLE_VALUE);
  unique_file_handle holder(raw);

  const auto opened = open_file_no_reparse(file);
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code, qcore::errors::kIoError);
  EXPECT_NE(opened.error().code,
            qcore::security::errors::kSecurityAccessDenied);
  EXPECT_NE(opened.error().code,
            qcore::security::errors::kSecurityReparsePointRejected);
  EXPECT_NE(opened.error().message.find("sharing violation"),
            std::string::npos);
}

// SEC-02: the owner-trust predicate (synthetic SIDs, Phase 05 seam)
// plus, when the test process can reassign ownership, an end-to-end
// rejection of a directory owned by an untrusted SID.
TEST(SecurityHardeningTest, SecureDirChecksOwnerSid) {
  std::vector<std::uint8_t> user_sid;
  ASSERT_TRUE(get_current_user_sid(user_sid));
  SID_IDENTIFIER_AUTHORITY nt_authority = SECURITY_NT_AUTHORITY;
  sid_guard system_sid;
  ASSERT_NE(::AllocateAndInitializeSid(&nt_authority, 1,
                                       SECURITY_LOCAL_SYSTEM_RID, 0, 0, 0, 0,
                                       0, 0, 0, &system_sid.sid),
            FALSE);
  sid_guard admins_sid;
  ASSERT_NE(::AllocateAndInitializeSid(&nt_authority, 2,
                                       SECURITY_BUILTIN_DOMAIN_RID,
                                       DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0,
                                       0, &admins_sid.sid),
            FALSE);
  SID_IDENTIFIER_AUTHORITY world_auth = SECURITY_WORLD_SID_AUTHORITY;
  sid_guard world_sid;
  ASSERT_NE(::AllocateAndInitializeSid(&world_auth, 1, SECURITY_WORLD_RID, 0,
                                       0, 0, 0, 0, 0, 0, &world_sid.sid),
            FALSE);
  sid_guard foreign_sid;
  ASSERT_NE(::AllocateAndInitializeSid(&nt_authority, 5,
                                       SECURITY_NT_NON_UNIQUE, 111, 222, 333,
                                       1001, 0, 0, 0, &foreign_sid.sid),
            FALSE);

  EXPECT_TRUE(qcore::security::detail::owner_sid_is_trusted(
      user_sid.data(), user_sid.data(), system_sid.sid, admins_sid.sid));
  EXPECT_TRUE(qcore::security::detail::owner_sid_is_trusted(
      system_sid.sid, user_sid.data(), system_sid.sid, admins_sid.sid));
  EXPECT_TRUE(qcore::security::detail::owner_sid_is_trusted(
      admins_sid.sid, user_sid.data(), system_sid.sid, admins_sid.sid));
  EXPECT_FALSE(qcore::security::detail::owner_sid_is_trusted(
      world_sid.sid, user_sid.data(), system_sid.sid, admins_sid.sid));
  EXPECT_FALSE(qcore::security::detail::owner_sid_is_trusted(
      foreign_sid.sid, user_sid.data(), system_sid.sid, admins_sid.sid));
  EXPECT_FALSE(qcore::security::detail::owner_sid_is_trusted(
      nullptr, user_sid.data(), system_sid.sid, admins_sid.sid));

  // End-to-end: reassign ownership to Everyone (needs
  // SeRestorePrivilege; enabled when available). When the platform
  // allows it, secure_data_directory must refuse with
  // kSecurityAccessDenied and leave the DACL untouched. When it does
  // not, the predicate assertions above are the binding coverage.
  temp_test_dir scratch(L"owner");
  const std::filesystem::path dir = scratch.path / L"owned";
  std::error_code ec;
  ASSERT_TRUE(std::filesystem::create_directories(dir, ec));
  HANDLE raw_token = nullptr;
  bool owner_reassigned = false;
  if (::OpenProcessToken(::GetCurrentProcess(),
                         TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY,
                         &raw_token) != FALSE) {
    unique_file_handle token(raw_token);
    TOKEN_PRIVILEGES privileges{};
    privileges.PrivilegeCount = 1;
    if (::LookupPrivilegeValueW(nullptr, L"SeRestorePrivilege",
                                &privileges.Privileges[0].Luid) != FALSE) {
      privileges.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
      static_cast<void>(::AdjustTokenPrivileges(
          token.native_handle(), FALSE, &privileges, 0, nullptr, nullptr));
      std::wstring mutable_dir = dir.native();
      owner_reassigned =
          ::SetNamedSecurityInfoW(mutable_dir.data(), SE_FILE_OBJECT,
                                  OWNER_SECURITY_INFORMATION, world_sid.sid,
                                  nullptr, nullptr, nullptr) ==
          ERROR_SUCCESS;
    }
  }
  if (owner_reassigned) {
    const auto secured = secure_data_directory(dir);
    ASSERT_FALSE(secured.has_value());
    EXPECT_EQ(secured.error().code,
              qcore::security::errors::kSecurityAccessDenied);
  } else {
    // Ownership could not be reassigned here: the directory is ours
    // and securing it must still succeed end-to-end.
    const auto secured = secure_data_directory(dir);
    ASSERT_TRUE(secured.has_value()) << secured.error().to_string();
    assert_dacl_is_protected_current_user_only(dir);
  }
}

#endif  // _WIN32

}  // namespace
