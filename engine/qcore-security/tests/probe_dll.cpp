// qcore-probe-dll — minimal test DLL for the APPLICATION_DIR load probe
// (Phase 05 coverage follow-up). DllMain does nothing but return TRUE;
// the exported function proves the load actually bound.
#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// GAP-01: the probe DLL carries a REAL import table (KERNEL32 +
// USER32 entries the loader must bind), so the side-by-side load
// proves dependent-DLL resolution under the hardened search
// order — not just mapping an import-free image.
extern "C" __declspec(dllexport) int qcore_probe_value() {
  const DWORD pid = ::GetCurrentProcessId();
  const int screens = ::GetSystemMetrics(SM_CXSCREEN);
  if (pid == 0 || screens <= 0) {
    return -1;
  }
  return 42;
}

// Second export exercising another imported API, so the import
// table cannot be optimized down to a single entry.
extern "C" __declspec(dllexport) unsigned long long qcore_probe_tick() {
  return static_cast<unsigned long long>(::GetTickCount64());
}

BOOL WINAPI DllMain(HINSTANCE /*instance*/, DWORD /*reason*/,
                    LPVOID /*reserved*/) {
  return TRUE;
}

#endif  // _WIN32
