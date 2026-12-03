// apps/qassimz-host/src/main.cpp — the QASSIMZ Host application (Phase 3,
// Step 4).
//
// Thin by design (plan §5.8, host.hpp): install the crash handler ->
// host::create(options) -> on success host.run() -> return its exit code.
// All behaviour lives in qcore-host; main only supplies the application
// identity (app_id "QASSIMZ.Host", title "QASSIMZ Host") and the crash
// dump directory. The window size/minimum stay at the window_options
// defaults (1280x800 client, 960x600 minimum — the Step 4 values), and
// icon_resource_id stays unset (IDI_APPLICATION) until the branded .ico
// lands from the local machine (Step 4 plan, open decision 1).

#include <windows.h>

#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include "qcore/diagnostics.hpp"
#include "qcore/host/host.hpp"
#include "qcore/security/process_hardening.hpp"

namespace {

// %LOCALAPPDATA% from the environment (kernel32 only — no shell32 link
// needed in main). Nullopt when the variable is missing or unreadable.
std::optional<std::filesystem::path> local_app_data_folder() {
  const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
  if (size == 0) {
    return std::nullopt;
  }
  std::wstring buffer(size, L'\0');
  const DWORD written =
      GetEnvironmentVariableW(L"LOCALAPPDATA", buffer.data(), size);
  if (written == 0 || written >= size) {
    return std::nullopt;
  }
  buffer.resize(written);
  return std::filesystem::path(buffer);
}

// Directory of this executable (fallback when %LOCALAPPDATA% is
// unavailable — essentially never on a real Windows session).
std::filesystem::path executable_directory() {
  wchar_t buffer[MAX_PATH];
  const DWORD size = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
  if (size == 0) {
    return std::filesystem::path(".");
  }
  return std::filesystem::path(buffer).parent_path();
}

}  // namespace

// SAL annotations match the wWinMain declaration in winbase.h — without
// them MSVC /analyze reports C28251 ("inconsistent annotation").
// _In_opt_ on prev_instance: it is always NULL on modern Windows.
int WINAPI wWinMain(_In_ HINSTANCE /*instance*/, _In_opt_ HINSTANCE /*prev_instance*/,
                    _In_ PWSTR /*command_line*/, _In_ int /*show_command*/) {
  // First statement of wWinMain: harden subsequent dynamic LoadLibrary calls
  // (CRT/static initializers execute before entry; pre-entry import-table
  // loads are restricted at link time by /DEPENDENTLOADFLAG:0xA00).
  // WebView2Loader.dll ships beside qassimz-host.exe, so APPLICATION_DIR is
  // permitted alongside SYSTEM32.
  const qcore::result<void> dll_hardened =
      qcore::security::harden_dll_loading(
          qcore::security::dll_search_scope::system32_and_application_dir);
  if (!dll_hardened.has_value()) {
    return qcore::host::kExitStartupFailure;
  }

  // Crash dumps go to the app's own folder, next to the window-state
  // file: %LOCALAPPDATA%\QASSIMZ.Host\crashes. Secure the directory with a
  // protected current-user-only DACL before installing the handler. A failure
  // fails startup loudly — running without the crash net would silently lose
  // the dump that proves a crash happened (Phase 02 crash proof).
  const std::optional<std::filesystem::path> local_app_data =
      local_app_data_folder();
  const std::filesystem::path dump_directory =
      local_app_data.has_value()
          ? *local_app_data / "QASSIMZ.Host" / "crashes"
          : executable_directory() / "crashes";
  const qcore::result<void> dump_dir_secured =
      qcore::security::secure_data_directory(dump_directory);
  if (!dump_dir_secured.has_value()) {
    return qcore::host::kExitStartupFailure;
  }
  const qcore::result<void> crash_handler =
      qcore::diagnostics::install_crash_handler(
          qcore::diagnostics::crash_handler_options{dump_directory});
  if (!crash_handler.has_value()) {
    return qcore::host::kExitStartupFailure;
  }

  qcore::host::host_options options;
  options.app_id = "QASSIMZ.Host";
  options.window.title = "QASSIMZ Host";

  // NOTE (run #32): NOT const — take_value() below is &&-qualified, so
  // std::move(created) must be a non-const rvalue; declaring this const
  // made the build fail with C2662 ("cannot convert 'this' pointer from
  // 'const result<...>' to 'result<...> &&'").
  qcore::result<std::unique_ptr<qcore::host::host>> created =
      qcore::host::host::create(options);
  if (!created.has_value()) {
    // The one startup-error -> exit-code mapping (host.hpp): a
    // missing or too-old WebView2 Runtime exits kExitRuntimeMissing,
    // every other startup failure kExitStartupFailure.
    return qcore::host::exit_code_for_startup_error(created.error());
  }
  auto app_host = std::move(created).take_value();
  if (app_host == nullptr) {
    return qcore::host::kExitStartupFailure;
  }
  return app_host->run();
}
