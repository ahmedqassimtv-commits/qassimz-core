// appdir_dll_probe — proves the side-by-side DLL load path under
// /DEPENDENTLOADFLAG:0xA00 (SYSTEM32 | APPLICATION_DIR) + runtime
// harden_dll_loading(system32_and_application_dir) (Phase 05 coverage
// follow-up, Win32 coverage rule 2026-12-03).
//
// Positive mode (default): qcore_probe_dll.dll sits beside this exe;
// LoadLibraryW with the BARE name must succeed and qcore_probe_value()
// must return 42. A full path would bypass search order and prove
// nothing, so the bare name is the point of the test.
//
// Negative mode (--expect-fail): the DLL exists only in the current
// working directory (CTest sets WORKING_DIRECTORY to a scratch dir
// holding the DLL, while the exe copy lives elsewhere without it).
// The bare-name load must FAIL — CWD is not in the hardened search
// path. Without this control the positive test could pass with a
// broken search order.
#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <exception>
#include <string>

#include "qcore/security/process_hardening.hpp"

namespace {

using probe_value_fn = int (*)();

bool file_exists(const wchar_t* path) {
  return ::GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

// Negative-mode preconditions, verified before the load attempt so a
// broken test setup fails loudly instead of passing vacuously: the
// DLL must be absent beside this exe and present in the CWD.
bool negative_preconditions_hold() {
  wchar_t exe_path[MAX_PATH];
  const DWORD exe_len = ::GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
  if (exe_len == 0 || exe_len >= MAX_PATH) {
    std::printf("FAIL: GetModuleFileNameW failed (error %lu)\n",
                static_cast<unsigned long>(::GetLastError()));
    return false;
  }
  std::wstring beside_exe(exe_path, exe_len);
  const std::size_t slash = beside_exe.find_last_of(L'\\');
  if (slash == std::wstring::npos) {
    return false;
  }
  beside_exe.resize(slash + 1);
  beside_exe += L"qcore_probe_dll.dll";
  if (file_exists(beside_exe.c_str())) {
    std::printf("FAIL: precondition broken: DLL exists beside the exe\n");
    return false;
  }
  wchar_t cwd[MAX_PATH];
  const DWORD cwd_len = ::GetCurrentDirectoryW(MAX_PATH, cwd);
  if (cwd_len == 0 || cwd_len >= MAX_PATH) {
    std::printf("FAIL: GetCurrentDirectoryW failed (error %lu)\n",
                static_cast<unsigned long>(::GetLastError()));
    return false;
  }
  std::wstring cwd_dll(cwd, cwd_len);
  cwd_dll += L"\\qcore_probe_dll.dll";
  if (!file_exists(cwd_dll.c_str())) {
    std::printf("FAIL: precondition broken: DLL missing from CWD\n");
    return false;
  }
  return true;
}

// GAP-01 subdir decision: APPLICATION_DIR covers the executable
// directory ONLY — subdirectories are not searched. The
// --expect-fail-subdir mode pins that: the DLL sits in
// <exe-dir>\probe-sub\ and the bare-name load must still fail.
bool subdir_preconditions_hold() {
  wchar_t exe_path[MAX_PATH];
  const DWORD exe_len = ::GetModuleFileNameW(nullptr, exe_path, MAX_PATH);
  if (exe_len == 0 || exe_len >= MAX_PATH) {
    return false;
  }
  std::wstring exe_dir(exe_path, exe_len);
  const std::size_t slash = exe_dir.find_last_of(L'\\');
  if (slash == std::wstring::npos) {
    return false;
  }
  exe_dir.resize(slash + 1);
  if (file_exists((exe_dir + L"qcore_probe_dll.dll").c_str())) {
    std::printf("FAIL: precondition broken: DLL exists beside the exe\n");
    return false;
  }
  if (!file_exists((exe_dir + L"probe-sub\\qcore_probe_dll.dll").c_str())) {
    std::printf("FAIL: precondition broken: DLL missing from subdir\n");
    return false;
  }
  return true;
}

int run(bool expect_fail, bool expect_fail_subdir) {
  if (expect_fail && !negative_preconditions_hold()) {
    return 1;
  }
  if (expect_fail_subdir && !subdir_preconditions_hold()) {
    return 1;
  }
  expect_fail = expect_fail || expect_fail_subdir;
  const auto hardened = qcore::security::harden_dll_loading(
      qcore::security::dll_search_scope::system32_and_application_dir);
  if (!hardened.has_value()) {
    std::printf("FAIL: harden_dll_loading: %s\n",
                hardened.error().to_string().c_str());
    return 1;
  }
  HMODULE module = ::LoadLibraryW(L"qcore_probe_dll.dll");
  const DWORD load_error = ::GetLastError();
  if (expect_fail) {
    if (module != nullptr) {
      std::printf("FAIL: bare-name load succeeded from CWD-only DLL\n");
      ::FreeLibrary(module);
      return 1;
    }
    // Only ERROR_MOD_NOT_FOUND proves the hardened search path refused
    // the CWD copy; any other failure (bad image, missing dependency)
    // would mean the load failed for an unrelated reason.
    if (load_error != ERROR_MOD_NOT_FOUND) {
      std::printf(
          "FAIL: bare-name load failed with error %lu, expected "
          "ERROR_MOD_NOT_FOUND (126)\n",
          static_cast<unsigned long>(load_error));
      return 1;
    }
    std::printf("PASS: bare-name load correctly refused (error %lu)\n",
                static_cast<unsigned long>(load_error));
    return 0;
  }
  if (module == nullptr) {
    std::printf("FAIL: LoadLibraryW bare name failed (error %lu)\n",
                static_cast<unsigned long>(load_error));
    return 1;
  }
  const probe_value_fn fn = reinterpret_cast<probe_value_fn>(
      ::GetProcAddress(module, "qcore_probe_value"));
  if (fn == nullptr) {
    std::printf("FAIL: qcore_probe_value not exported (error %lu)\n",
                static_cast<unsigned long>(::GetLastError()));
    ::FreeLibrary(module);
    return 1;
  }
  const int value = fn();
  // The tick export proves a second imported API bound and ran.
  using tick_fn = unsigned long long (*)();
  const tick_fn tick = reinterpret_cast<tick_fn>(
      ::GetProcAddress(module, "qcore_probe_tick"));
  const bool tick_ok = tick != nullptr && tick() != 0;
  ::FreeLibrary(module);
  if (!tick_ok) {
    std::printf("FAIL: qcore_probe_tick missing or returned 0\n");
    return 1;
  }
  if (value != 42) {
    std::printf("FAIL: qcore_probe_value returned %d, expected 42\n", value);
    return 1;
  }
  std::printf("PASS: side-by-side DLL loaded by bare name, value 42\n");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  // The probe builds std::wstring paths, whose allocation can throw;
  // an exception escaping main is a tidy bugprone-exception-escape
  // error and, worse, an ambiguous test outcome. Report and fail.
  try {
    const bool expect_fail =
        argc > 1 && std::strcmp(argv[1], "--expect-fail") == 0;
    const bool expect_fail_subdir =
        argc > 1 && std::strcmp(argv[1], "--expect-fail-subdir") == 0;
    return run(expect_fail, expect_fail_subdir);
  } catch (const std::exception& e) {
    std::printf("FAIL: exception escaped probe body: %s\n", e.what());
    return 1;
  } catch (...) {
    std::printf("FAIL: unknown exception escaped probe body\n");
    return 1;
  }
}

#endif  // _WIN32
