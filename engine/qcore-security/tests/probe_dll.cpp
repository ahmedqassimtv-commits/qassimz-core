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

extern "C" __declspec(dllexport) int qcore_probe_value() { return 42; }

BOOL WINAPI DllMain(HINSTANCE /*instance*/, DWORD /*reason*/,
                    LPVOID /*reserved*/) {
  return TRUE;
}

#endif  // _WIN32
