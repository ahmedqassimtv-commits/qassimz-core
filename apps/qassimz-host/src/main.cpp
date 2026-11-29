// apps/qassimz-host/src/main.cpp — Step 1 wiring stub.
// The real main() (install diagnostics → host::create → host::run) lands in
// Step 4. This stub exists so the executable target (WIN32 subsystem,
// manifest, WebView2Loader.dll copy) can be verified in CI now.

#include <windows.h>

int WINAPI wWinMain(HINSTANCE /*instance*/, HINSTANCE /*prev_instance*/,
                    PWSTR /*command_line*/, int /*show_command*/) {
  return 0;
}
