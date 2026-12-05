// test_appdir_dll_standard_user — proves the app-directory DLL
// probe under a standard-user account: the bare-name load from the
// application directory succeeds, and the hardened search order
// still refuses a load that excludes the application directory; it
// requires a standard-user session and is not run by the hosted CI
// (GitHub Windows runners are administrators) — CI compiles it, and
// each test fails loudly when elevated; it runs under
// QASSIMZ_STANDARD_USER_TESTS=ON on a standard-user machine
// (Phase 06 Step 4, item 4.2 — declared gap on hosted CI).
#include <gtest/gtest.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "qcore/security/process_hardening.hpp"

namespace {

using probe_value_fn = int (*)();

// A standard-user test that passes as administrator proves
// nothing: fail loudly when the process token is elevated.
bool process_is_elevated() {
  HANDLE token = nullptr;
  if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token) ==
      FALSE) {
    return true;  // cannot prove standard user: treat as elevated
  }
  TOKEN_ELEVATION elevation{};
  DWORD returned = 0;
  const BOOL queried = ::GetTokenInformation(
      token, TokenElevation, &elevation, sizeof(elevation), &returned);
  ::CloseHandle(token);
  return queried == FALSE || elevation.TokenIsElevated != 0;
}

}  // namespace

TEST(AppdirDllStandardUserTest, BareNameLoadFromAppDirSucceeds) {
  ASSERT_FALSE(process_is_elevated())
      << "standard-user test requires a non-elevated token; run it "
         "from a standard-user session (QASSIMZ_STANDARD_USER_TESTS)";
  const auto hardened = qcore::security::harden_dll_loading(
      qcore::security::dll_search_scope::system32_and_application_dir);
  ASSERT_TRUE(hardened.has_value()) << hardened.error().to_string();
  HMODULE module = ::LoadLibraryW(L"qcore_probe_dll.dll");
  if (module == nullptr) {
    FAIL() << "LoadLibraryW failed: " << ::GetLastError();
    return;
  }
  ASSERT_NE(module, nullptr);
  const probe_value_fn fn = reinterpret_cast<probe_value_fn>(
      ::GetProcAddress(module, "qcore_probe_value"));
  if (fn == nullptr) {
    ::FreeLibrary(module);
    FAIL() << "GetProcAddress failed: " << ::GetLastError();
    return;
  }
  ASSERT_NE(fn, nullptr);
  EXPECT_EQ(fn(), 42);
  ::FreeLibrary(module);
}

TEST(AppdirDllStandardUserTest, HardenedOrderRefusesNonAppDirLoad) {
  ASSERT_FALSE(process_is_elevated())
      << "standard-user test requires a non-elevated token; run it "
         "from a standard-user session (QASSIMZ_STANDARD_USER_TESTS)";
  const auto hardened = qcore::security::harden_dll_loading(
      qcore::security::dll_search_scope::system32_and_application_dir);
  ASSERT_TRUE(hardened.has_value()) << hardened.error().to_string();
  // Excluding the application directory from the search must refuse
  // the probe DLL with ERROR_MOD_NOT_FOUND: the hardened order
  // never falls back to the CWD or PATH for it.
  HMODULE module = ::LoadLibraryExW(
      L"qcore_probe_dll.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  const DWORD load_error = ::GetLastError();
  EXPECT_EQ(module, nullptr);
  EXPECT_EQ(load_error, static_cast<DWORD>(ERROR_MOD_NOT_FOUND));
  if (module != nullptr) {
    ::FreeLibrary(module);
  }
}
