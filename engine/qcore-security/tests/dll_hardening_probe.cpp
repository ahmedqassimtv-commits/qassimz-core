// Standalone subprocess probe for qcore::security::harden_dll_loading
// (Phase 05 PR 1, Commit 3).
//
// Runs in a fresh Windows process (so SetDefaultDllDirectories /
// SetDllDirectoryW do not mutate the main GTest runner process).
// Usage:
//   qcore-security-dll-probe            -> exercises system32_only (0x800)
//   qcore-security-dll-probe --app-dir  -> exercises system32_and_application_dir
//                                          (0xA00, matching qassimz-host)
// Verifies:
//   1. harden_dll_loading(scope) succeeds and is idempotent.
//   2. GetDllDirectoryW returns 0 (CWD removed from legacy DLL search order).
//   3. Loading a system DLL (kernel32.dll) still succeeds; loading a missing
//      DLL from CWD fails cleanly.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <cstdio>
#include <string_view>

#include "qcore/security/process_hardening.hpp"

int wmain(int argc, wchar_t* argv[]) {
  qcore::security::dll_search_scope scope =
      qcore::security::dll_search_scope::system32_only;
  if (argc >= 2 && argv[1] != nullptr &&
      std::wstring_view(argv[1]) == L"--app-dir") {
    scope = qcore::security::dll_search_scope::system32_and_application_dir;
  }

  const qcore::result<void> first =
      qcore::security::harden_dll_loading(scope);
  if (!first.has_value()) {
    std::fprintf(stderr, "dll-probe: first harden_dll_loading failed: %s\n",
                 first.error().to_string().c_str());
    return 1;
  }

  // Must be idempotent when invoked more than once.
  const qcore::result<void> second =
      qcore::security::harden_dll_loading(scope);
  if (!second.has_value()) {
    std::fprintf(stderr, "dll-probe: second harden_dll_loading failed: %s\n",
                 second.error().to_string().c_str());
    return 2;
  }

  std::array<wchar_t, MAX_PATH> dll_dir{};
  const DWORD dir_len = ::GetDllDirectoryW(
      static_cast<DWORD>(dll_dir.size()), dll_dir.data());
  if (dir_len != 0) {
    std::fprintf(stderr,
                 "dll-probe: expected empty GetDllDirectoryW, got len=%lu\n",
                 static_cast<unsigned long>(dir_len));
    return 3;
  }

  // System32 DLLs must remain loadable after hardening.
  HMODULE kernel32 = ::LoadLibraryW(L"kernel32.dll");
  if (kernel32 == nullptr) {
    std::fprintf(stderr,
                 "dll-probe: LoadLibraryW(kernel32.dll) failed (win32=%lu)\n",
                 static_cast<unsigned long>(::GetLastError()));
    return 4;
  }
  static_cast<void>(::FreeLibrary(kernel32));

  // A nonexistent DLL name must fail cleanly.
  HMODULE missing = ::LoadLibraryW(L"qassimz_nonexistent_probe_dll.dll");
  if (missing != nullptr) {
    static_cast<void>(::FreeLibrary(missing));
    std::fprintf(stderr, "dll-probe: unexpected load of nonexistent DLL\n");
    return 5;
  }

  return 0;
}
