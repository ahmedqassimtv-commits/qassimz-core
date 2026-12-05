// qcore-probe-dll-delayload — probe DLL carrying BOTH special-import
// properties in one image (Phase 06 Step 4, item 4.3b; Phase 05 §9
// "DLL with special imports" gap):
//
// - a DELAY-LOADED import of USER32: linked with /DELAYLOAD:user32.dll,
//   so GetSystemMetrics is unresolved at load time and bound by the
//   delay-load helper on first use — under the hardened search order
//   that binding must still find the real System32 USER32.
// - a FORWARDED export: qcore_probe_forwarded is forwarded to
//   KERNEL32.GetTickCount64 in probe_dll_delayload.def, so resolving
//   the export goes through the loader's forwarder path.
//
// The appdir probe loads this DLL by bare name from the application
// directory and asserts both properties work; the negative control
// proves a delay-loaded image is not a way around the search order.
#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

// Calls through the delay-loaded USER32 import. Returns the real
// screen metric (>0 on any desktop session), or -1 when the call
// produced nothing sane. The first call is what triggers the
// delay-load binding.
extern "C" __declspec(dllexport) int qcore_probe_delayload_value() {
  const int screens = ::GetSystemMetrics(SM_CXSCREEN);
  if (screens <= 0) {
    return -1;
  }
  return screens;
}

BOOL WINAPI DllMain(HINSTANCE /*instance*/, DWORD /*reason*/,
                    LPVOID /*reserved*/) {
  return TRUE;
}

#endif  // _WIN32
