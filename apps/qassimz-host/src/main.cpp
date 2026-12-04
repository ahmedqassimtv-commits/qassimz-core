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
#include "qcore/storage/errors.hpp"
#include "qcore/storage/instance_lock.hpp"

#include "host_paths.hpp"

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

// APP-04: startup failures before the window exists are reported
// explicitly (the old code silently fell back to an
// executable-directory crash folder and exited without a word).
void report_startup_failure(const std::string& message) {
  const std::wstring wide(message.begin(), message.end());
  ::MessageBoxW(nullptr, wide.c_str(), L"QASSIMZ Host",
                MB_OK | MB_ICONERROR);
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
  // APP-04: no executable-directory fallback — a missing
  // LOCALAPPDATA or an over-long path fails startup explicitly.
  const auto data_directory =
      qassimz::host_app::resolve_data_directory(local_app_data);
  if (!data_directory.has_value()) {
    report_startup_failure(data_directory.error().to_string());
    return qcore::host::kExitStartupFailure;
  }
  const auto dump_directory =
      qassimz::host_app::resolve_dump_directory(local_app_data);
  if (!dump_directory.has_value()) {
    report_startup_failure(dump_directory.error().to_string());
    return qcore::host::kExitStartupFailure;
  }
  const qcore::result<void> dump_dir_secured =
      qcore::security::secure_data_directory(dump_directory.value());
  if (!dump_dir_secured.has_value()) {
    report_startup_failure(dump_dir_secured.error().to_string());
    return qcore::host::kExitStartupFailure;
  }
  // APP-05: single-instance lock, held for the process lifetime
  // (the OS releases it on exit, including crashes). A second
  // instance exits explicitly instead of racing the first over
  // the same data directory.
  auto instance = qcore::storage::instance_lock::acquire(
      qassimz::host_app::instance_lock_file(data_directory.value()));
  if (!instance.has_value()) {
    if (instance.error().code ==
        qcore::storage::errors::kStorageAlreadyRunning) {
      report_startup_failure("QASSIMZ Host is already running.");
    } else {
      report_startup_failure(instance.error().to_string());
    }
    return qcore::host::kExitStartupFailure;
  }
  const qcore::storage::instance_lock instance_lock =
      std::move(instance).take_value();
  const qcore::result<void> crash_handler =
      qcore::diagnostics::install_crash_handler(
          qcore::diagnostics::crash_handler_options{dump_directory.value()});
  if (!crash_handler.has_value()) {
    return qcore::host::kExitStartupFailure;
  }

  qcore::host::host_options options;
  options.app_id = "QASSIMZ.Host";
  options.window.title = "QASSIMZ Host";
  // Bounded teardown (Issue #28): explicit so the app's shutdown
  // bound is a visible choice, not an inherited default.
  options.teardown_watchdog_deadline = std::chrono::seconds(15);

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
