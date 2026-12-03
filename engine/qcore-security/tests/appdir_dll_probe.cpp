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

#include "qcore/security/process_hardening.hpp"

namespace {

using probe_value_fn = int (*)();

int run(bool expect_fail) {
  const auto hardened = qcore::security::harden_dll_loading(
      qcore::security::dll_search_scope::system32_and_application_dir);
  if (!hardened.has_value()) {
    std::printf("FAIL: harden_dll_loading: %s\n",
                hardened.error().to_string().c_str());
    return 1;
  }
  HMODULE module = ::LoadLibraryW(L"qcore_probe_dll.dll");
  if (expect_fail) {
    if (module != nullptr) {
      std::printf("FAIL: bare-name load succeeded from CWD-only DLL\n");
      ::FreeLibrary(module);
      return 1;
    }
    std::printf("PASS: bare-name load correctly refused (error %lu)\n",
                static_cast<unsigned long>(::GetLastError()));
    return 0;
  }
  if (module == nullptr) {
    std::printf("FAIL: LoadLibraryW bare name failed (error %lu)\n",
                static_cast<unsigned long>(::GetLastError()));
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
  ::FreeLibrary(module);
  if (value != 42) {
    std::printf("FAIL: qcore_probe_value returned %d, expected 42\n", value);
    return 1;
  }
  std::printf("PASS: side-by-side DLL loaded by bare name, value 42\n");
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  const bool expect_fail = argc > 1 && std::strcmp(argv[1], "--expect-fail") == 0;
  return run(expect_fail);
}

#endif  // _WIN32
