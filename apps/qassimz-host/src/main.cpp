// apps/qassimz-host/src/main.cpp — Step 1 wiring stub.
// The real main() (install diagnostics → host::create → host::run) lands in
// Step 4. This stub exists so the executable target (WIN32 subsystem,
// manifest, WebView2Loader.dll copy) can be verified in CI now.

#include <windows.h>

// SAL annotations match the wWinMain declaration in winbase.h — without
// them MSVC /analyze reports C28251 ("inconsistent annotation").
// _In_opt_ on prev_instance: it is always NULL on modern Windows.
int WINAPI wWinMain(_In_ HINSTANCE /*instance*/, _In_opt_ HINSTANCE /*prev_instance*/,
                    _In_ PWSTR /*command_line*/, _In_ int /*show_command*/) {
  return 0;
}
