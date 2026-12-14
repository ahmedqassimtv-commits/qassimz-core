// apps/qassimz-host/src/main.cpp — the QASSIMZ Host application (Phase 3,
// Step 4).
//
// Thin by design (plan §5.8, host.hpp): install the crash handler ->
// host::create(options) -> on success host.run() -> return its exit code.
// All behaviour lives in qcore-host; main only supplies the application
// identity (app_id "QASSIMZ.Host", title "QASSIMZ Host"), the crash
// dump directory, and the storage root (Phase 06 Step 1: the host's
// storage runtime owns the single-instance lock and the whole storage
// stack under that root; storage startup failures are reported here
// with a message box). The window size/minimum stay at the window_options
// defaults (1280x800 client, 960x600 minimum — the Step 4 values), and
// icon_resource_id stays unset (IDI_APPLICATION) until the branded .ico
// lands from the local machine (Step 4 plan, open decision 1).

#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qcore/diagnostics.hpp"
#include "qcore/host/activation.hpp"
#include "qcore/host/bridge.hpp"
#include "qcore/host/host.hpp"
#include "qcore/json/json.hpp"
#include "qcore/logging.hpp"
#include "qcore/path_text.hpp"
#include "qcore/resource.hpp"
#include "qcore/security/process_hardening.hpp"
#include "qcore/storage/errors.hpp"

#include "app_state.hpp"
#include "selftest.hpp"
#include "association_win32.hpp"
#include "command_line.hpp"
#include "crash_notice.hpp"
#include "document_open.hpp"
#include "host_paths.hpp"
#include "protocol_url.hpp"
#include "recent_projects.hpp"
#include "recent_projects_bridge.hpp"
#include "single_instance_handoff.hpp"

namespace {

// APP-04: startup failures before the window exists are reported
// explicitly (the old code silently fell back to an
// executable-directory crash folder and exited without a word).
// UTF-8 -> UTF-16 via MultiByteToWideChar: storage error messages
// carry filesystem paths, which may be non-ASCII (Arabic user
// names) — a byte-wise widening would mangle exactly the text the
// user needs to read.
void report_message(const std::string& message, UINT icon,
                    HWND owner = nullptr) {
  std::wstring wide;
  const int needed = ::MultiByteToWideChar(
      CP_UTF8, 0, message.data(), static_cast<int>(message.size()),
      nullptr, 0);
  if (needed > 0) {
    wide.resize(static_cast<std::size_t>(needed));
    ::MultiByteToWideChar(CP_UTF8, 0, message.data(),
                          static_cast<int>(message.size()), wide.data(),
                          needed);
  }
  ::MessageBoxW(owner, wide.c_str(), L"QASSIMZ Host", MB_OK | icon);
}

void report_startup_failure(const std::string& message) {
  report_message(message, MB_ICONERROR);
}

struct frame_smoke_paths {
  std::filesystem::path clip;
  std::filesystem::path state;
  std::filesystem::path result;
};

std::optional<frame_smoke_paths> frame_smoke_mode(const wchar_t* command_line) {
  if (command_line == nullptr || std::wstring_view(command_line) != L"--selftest-first-frame") {
    return std::nullopt;
  }
  // Heap, not a 64 KiB stack buffer: /analyze reports C6262 above 16 KiB.
  std::wstring executable(32768U, L'\0');
  const DWORD length = ::GetModuleFileNameW(
      nullptr, executable.data(), static_cast<DWORD>(executable.size()));
  if (length == 0U || length >= executable.size()) {
    return frame_smoke_paths{};
  }
  executable.resize(static_cast<std::size_t>(length));
  const auto root = std::filesystem::path(executable).parent_path();
  return frame_smoke_paths{root / "first-frame-colors.mp4", root / "first-frame-state",
                           root / "first-frame-result.txt"};
}

// The bridge can request a picker, never name a file. Selection is local to
// this native dialog and the selected path does not go back to the renderer.
qcore::result<bool> choose_preview_file(qcore::host::host& app) {
  using result_type = qcore::result<bool>;
  const auto error = [](const char* message) {
    return result_type::err(qcore::make_error(qcore::errors::kIoError, message,
                                              "first-frame-picker"));
  };
  Microsoft::WRL::ComPtr<IFileOpenDialog> picker;
  if (FAILED(::CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(picker.GetAddressOf())))) {
    return error("could not create the native file picker");
  }
  FILEOPENDIALOGOPTIONS options{};
  const COMDLG_FILTERSPEC filters[] = {{L"MP4 video", L"*.mp4"}};
  if (FAILED(picker->GetOptions(&options)) ||
      FAILED(picker->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_FILEMUSTEXIST |
                               FOS_PATHMUSTEXIST | FOS_NODEREFERENCELINKS)) ||
      FAILED(picker->SetFileTypes(1U, filters))) {
    return error("could not configure the native file picker");
  }
  const HRESULT shown = picker->Show(static_cast<HWND>(app.window_handle()));
  if (shown == HRESULT_FROM_WIN32(ERROR_CANCELLED)) {
    return result_type::ok(false);
  }
  if (FAILED(shown)) {
    return error("could not complete native file selection");
  }
  Microsoft::WRL::ComPtr<IShellItem> item;
  if (FAILED(picker->GetResult(item.GetAddressOf()))) {
    return error("no native file selection was returned");
  }
  PWSTR path = nullptr;
  const HRESULT path_status = item->GetDisplayName(SIGDN_FILESYSPATH, &path);
  const auto free_path = [](wchar_t* value) noexcept { ::CoTaskMemFree(value); };
  const std::unique_ptr<wchar_t, decltype(free_path)> owned_path(path, free_path);
  if (FAILED(path_status) || !owned_path) {
    return error("selection has no local filesystem path");
  }
  const auto started = app.request_first_frame(std::filesystem::path(owned_path.get()));
  if (!started.has_value()) {
    return result_type::err(started.error());
  }
  return result_type::ok(true);
}

}  // namespace

// SAL annotations match the wWinMain declaration in winbase.h — without
// them MSVC /analyze reports C28251 ("inconsistent annotation").
// _In_opt_ on prev_instance: it is always NULL on modern Windows.
int WINAPI wWinMain(_In_ HINSTANCE /*instance*/, _In_opt_ HINSTANCE /*prev_instance*/,
                    _In_ PWSTR command_line, _In_ int /*show_command*/) {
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

  const auto frame_smoke = frame_smoke_mode(command_line);
  if (frame_smoke && frame_smoke->clip.empty()) {
    return qcore::host::kExitStartupFailure;
  }

  // ORDER 54 Stage 1C / PR 4: parse the command line for an optional document
  // path or qassimz:// protocol URL. Invalid inputs are rejected with a named
  // error and logged, and the app starts normally without a document.
  std::optional<qassimz::host_app::launch_request> startup_launch;
  const qcore::result<std::optional<qassimz::host_app::launch_request>>
      parsed_cli = qassimz::host_app::parse_launch_win32(command_line);
  if (parsed_cli.has_value()) {
    startup_launch = parsed_cli.value();
  } else {
    qcore::logging::logger::instance().warning(
        "command-line document argument rejected: " +
            parsed_cli.error().to_string(),
        "qassimz.host.cli");
  }

  // Crash dumps go to the app's own folder, next to the window-state
  // file: %LOCALAPPDATA%\QASSIMZ.Host\crashes. Secure the directory with a
  // protected current-user-only DACL before installing the handler. A failure
  // fails startup loudly — running without the crash net would silently lose
  // the dump that proves a crash happened (Phase 02 crash proof).
  // D-15: the root is resolved once through the known-folder API
  // (never the LOCALAPPDATA environment variable, which the
  // launching process controls) and every consumer below derives
  // from it: data directory, crash dumps, storage root, window
  // state, and the WebView2 user-data folder.
  const auto local_app_data = qassimz::host_app::known_local_app_data();
  if (!local_app_data.has_value()) {
    report_startup_failure(local_app_data.error().to_string());
    return qcore::host::kExitStartupFailure;
  }
  // APP-04: no executable-directory fallback — an unresolvable
  // root or an over-long path fails startup explicitly.
  const auto data_directory = frame_smoke
      ? qcore::result<std::filesystem::path>::ok(frame_smoke->state)
      : qassimz::host_app::resolve_data_directory(local_app_data.value());
  if (!data_directory.has_value()) {
    report_startup_failure(data_directory.error().to_string());
    return qcore::host::kExitStartupFailure;
  }
  // E0.9 / GAP-02: the headless settings-save self-test. It exists because
  // nothing in the host could perform a settings save, so the manual check
  // that proves atomic_file survives a real Defender lock could not be run by
  // anyone. It runs only when the flag is present: no window, no host, no
  // bridge. Its saves go to a throwaway directory it creates and deletes, so
  // the owner's real configuration is never touched; only the transcript log
  // is written here, beside the app's own data.
  const qassimz::host_app::settings_selftest_request selftest =
      qassimz::host_app::parse_settings_selftest_flag_win32(command_line);
  if (selftest.present) {
    const bool passed = qassimz::host_app::run_settings_save_selftest(
        data_directory.value(), selftest.saves);
    return passed ? qcore::host::kExitClean
                  : qcore::host::kExitStartupFailure;
  }

  const auto dump_directory = frame_smoke
      ? qcore::result<std::filesystem::path>::ok(frame_smoke->state / "crashes")
      : qassimz::host_app::resolve_dump_directory(local_app_data.value());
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
  // APP-05 (Phase 06 Step 1): the single-instance lock is owned by
  // the host's storage runtime now (storage_runtime acquires
  // <data dir>/instance.lock before touching any other storage
  // file), so main no longer acquires it directly. A second
  // instance surfaces from host::create as kStorageAlreadyRunning
  // and is reported below with the same explicit message.
  const qcore::result<void> crash_handler =
      qcore::diagnostics::install_crash_handler(
          qcore::diagnostics::crash_handler_options{dump_directory.value()});
  if (!crash_handler.has_value()) {
    return qcore::host::kExitStartupFailure;
  }

  qcore::host::host_options options;
  options.app_id = "QASSIMZ.Host";
  options.window.title = "QASSIMZ Host";
  // Storage bring-up (Phase 06 Step 1): the host opens its storage
  // stack under the data directory (the same root the crash dumps
  // and window state already use — one root, no scattered state).
  options.storage_root = data_directory.value();
  // D-15: window state and the WebView2 user-data folder derive
  // from the same resolved root (the host's own known-folder
  // derivation stays as the embedder fallback when these are
  // unset; here they are always set, so one root governs all).
  options.window.state_file =
      data_directory.value() / "host" / "window_state.json";
  options.webview.user_data_folder =
      data_directory.value() / "host" / "WebView2";
  // Worker supervision (Phase 06 Step 2): the host launches and
  // supervises qassimz-ipc-worker beside this executable. A
  // worker failure degrades visibly (below) instead of failing
  // startup.
  options.enable_worker = true;
  options.enable_first_frame = true;
  // Degradation after startup is visible (Phase 06): the host
  // delivers each episode once through the message loop (never
  // inside its timer poll); the app shows one warning box owned
  // to the host window. A degradation already present at
  // startup is covered by the startup box below instead, so it
  // is reported exactly once.
  // D-07: the callback captures a shared state cell by value,
  // never a reference to a stack local — an embedder that builds
  // host_options in a helper (or moves the host) must not leave
  // the callback holding a dangling reference.
  auto host_cell = std::make_shared<qcore::host::host*>(nullptr);
  // D-09: one degradation box at a time. A modal box pumps a
  // nested message loop, so a second degradation can arrive
  // while the first box is up; it is queued and shown once,
  // combined, after the first box closes — never as a second
  // simultaneous box.
  struct degradation_box_state {
    bool showing = false;
    std::string queued;
  };
  auto box_state = std::make_shared<degradation_box_state>();
  const auto show_degradation_box = [host_cell, box_state](
                                        const std::string& reason) {
    if (box_state->showing) {
      if (!box_state->queued.empty()) {
        box_state->queued += "\n";
      }
      box_state->queued += reason;
      return;
    }
    box_state->showing = true;
    std::string current = reason;
    while (true) {
      qcore::host::host* const host_ptr = *host_cell;
      const HWND owner =
          host_ptr != nullptr
              ? static_cast<HWND>(host_ptr->window_handle())
              : nullptr;
      report_message(
          "QASSIMZ Host degraded while running.\n\n" + current +
              "\n\nThe host keeps running with the affected feature "
              "disabled.",
          MB_ICONWARNING, owner);
      if (box_state->queued.empty()) {
        break;
      }
      current = box_state->queued;
      box_state->queued.clear();
    }
    box_state->showing = false;
  };
  // A modal box would block the headless frame smoke with no diagnostic;
  // in smoke mode a degradation is logged and the frame verdict decides.
  const bool headless_smoke = frame_smoke.has_value();
  options.on_degraded =
      headless_smoke
          ? std::function<void(const std::string&)>([](const std::string& reason) {
              qcore::logging::logger::instance().warning(
                  "degraded during the first-frame smoke: " + reason,
                  "qassimz.host.first_frame");
            })
          : std::function<void(const std::string&)>(show_degradation_box);
  // Activation records (ORDER 54 Stage 1 PR 3 & PR 4): poll the secured data
  // directory for handoff records from second instances and notify the UI.
  // Protocol-originated opens outside known roots ask the user once per path
  // for the session (ORDER 54 rule 65).
  auto open_policy = std::make_shared<qassimz::host_app::protocol_open_policy>(
      std::vector<std::filesystem::path>{data_directory.value()});
  options.activation_root = data_directory.value();
  options.on_activation =
      [host_cell, open_policy](const qcore::host::activation_request& request) {
        qcore::logging::logger::instance().info(
            "activation request received (origin=" + request.origin + ")",
            "qassimz.host.activation");
        qcore::host::host* const host_ptr = *host_cell;
        const HWND owner =
            (host_ptr != nullptr && host_ptr->window_handle() != nullptr)
                ? static_cast<HWND>(host_ptr->window_handle())
                : nullptr;
        if (request.origin == "protocol") {
          const std::filesystem::path doc_path =
              qcore::path_from_utf8(request.path);
          if (!open_policy->is_in_known_root(doc_path)) {
            auto remembered = open_policy->remembered(request.path);
            if (!remembered.has_value()) {
              const std::string prompt =
                  "Open document requested via qassimz:// link?\n\n" +
                  request.path;
              std::wstring wide_prompt;
              const int needed = ::MultiByteToWideChar(
                  CP_UTF8, 0, prompt.data(), static_cast<int>(prompt.size()),
                  nullptr, 0);
              if (needed > 0) {
                wide_prompt.resize(static_cast<std::size_t>(needed));
                ::MultiByteToWideChar(
                    CP_UTF8, 0, prompt.data(), static_cast<int>(prompt.size()),
                    wide_prompt.data(), needed);
              }
              const int answer = ::MessageBoxW(
                  owner, wide_prompt.c_str(), L"QASSIMZ Host",
                  MB_YESNO | MB_ICONQUESTION);
              const auto choice =
                  (answer == IDYES)
                      ? qassimz::host_app::protocol_open_policy::decision::allow
                      : qassimz::host_app::protocol_open_policy::decision::deny;
              open_policy->remember(request.path, choice);
              remembered = choice;
            }
            if (remembered.value_or(
                    qassimz::host_app::protocol_open_policy::decision::deny) ==
                qassimz::host_app::protocol_open_policy::decision::deny) {
              if (host_ptr != nullptr) {
                static_cast<void>(host_ptr->ack_pending_document());
              }
              return;
            }
          }
        }
        if (owner != nullptr) {
          if (::IsIconic(owner) != FALSE) {
            ::ShowWindow(owner, SW_RESTORE);
          }
          ::SetForegroundWindow(owner);
        }
      };
  // Worker binary verification (Phase 06 Step 3) stays at its
  // secure default (require_signed_worker = true). Since Order 52
  // (PR #57) the trust root is the build-generated SHA-256 pin: the
  // worker is trusted when its bytes match kPinnedWorkerDigest
  // (constant-time compare) or when Authenticode vouches for it with
  // the pinned signer thumbprint. A worker that matches neither fails
  // closed with kSecurityWorkerIntegrityMismatch (2020). No
  // code-signing certificate is required.
  // The signed manifest (worker-manifest.json + .sig) and the
  // rollback guard are verified whenever the manifest is present, and
  // always on the Authenticode path; a build that ships no manifest
  // launches on the pinned digest alone. Packaging that ships a
  // manifest keeps the rollback guard. See
  // docs/ENGINE_CHANGE_REGISTER.md REG-042.
  // NOTE (run #32): NOT const — take_value() below is &&-qualified, so
  // std::move(created) must be a non-const rvalue; declaring this const
  // made the build fail with C2662 ("cannot convert 'this' pointer from
  // 'const result<...>' to 'result<...> &&'").
  qcore::result<std::unique_ptr<qcore::host::host>> created =
      qcore::host::host::create(options);
  if (!created.has_value()) {
    const qcore::error& error = created.error();
    // Storage failures are user-visible (Phase 06 Step 1): the
    // host never runs on half a storage stack, and the user sees
    // what failed, with the path and the real error code. The
    // classification is by origin (error category), not by code
    // range: storage_runtime stamps every storage bring-up failure
    // "qcore.host.storage" or "qcore.storage" — including wrapped
    // security/argument/internal failures — so none can fall
    // through to a silent exit. The already-running case keeps its
    // dedicated message.
    if (error.code == qcore::storage::errors::kStorageAlreadyRunning) {
      const qassimz::host_app::already_running_outcome outcome =
          qassimz::host_app::handle_already_running_launch(
              data_directory.value(), startup_launch,
              qcore::host::kExitStartupFailure);
      if (outcome.show_message) {
        report_startup_failure(outcome.message);
      }
      return outcome.exit_code;
    }
    if (error.category == "qcore.host.storage" ||
        error.category == "qcore.storage") {
      report_startup_failure(
          "QASSIMZ Host could not open its storage.\n\n" + error.message +
          "\n\nError code: " + std::to_string(error.code));
      return qcore::host::kExitStartupFailure;
    }
    // The one startup-error -> exit-code mapping (host.hpp): a
    // missing or too-old WebView2 Runtime exits kExitRuntimeMissing,
    // every other startup failure kExitStartupFailure.
    return qcore::host::exit_code_for_startup_error(error);
  }
  auto app_host = std::move(created).take_value();
  if (app_host == nullptr) {
    return qcore::host::kExitStartupFailure;
  }
  *host_cell = app_host.get();

  // ORDER 54 Stage 1 PR 4 (rule 37): register per-user .qdt and qassimz://
  // associations ONLY after host::create() succeeds and the activation root
  // is live. Best-effort: never steals an existing default handler and never
  // blocks host startup.
  if (!frame_smoke) {
    std::wstring exe_buf(32768, L'\0');
    const DWORD exe_len =
        ::GetModuleFileNameW(nullptr, exe_buf.data(),
                             static_cast<DWORD>(exe_buf.size()));
    if (exe_len > 0 && exe_len < exe_buf.size()) {
      exe_buf.resize(static_cast<std::size_t>(exe_len));
      qassimz::host_app::association_options assoc_options;
      assoc_options.executable_path = std::filesystem::path(exe_buf);
      assoc_options.manifest_path =
          data_directory.value() / "uninstall_associations.txt";
      const auto registered =
          qassimz::host_app::register_per_user_associations(assoc_options);
      if (!registered.has_value()) {
        qcore::logging::logger::instance().warning(
            "per-user association registration failed: " +
                registered.error().to_string(),
            "qassimz.host.association");
      }
    }
  }

  // ORDER 54 Stage 1A/1C: sweep stale activation records left by any crashed
  // second process, and if a document path was passed on the command line,
  // verify it can be opened read-only without following reparse points.
  const qcore::result<std::size_t> swept =
      qcore::host::sweep_activation_dir(data_directory.value());
  if (!swept.has_value()) {
    qcore::logging::logger::instance().warning(
        "activation directory sweep failed: " + swept.error().to_string(),
        "qassimz.host.activation");
  }
  if (startup_launch.has_value()) {
    const auto opened = qassimz::host_app::open_document_readonly_no_reparse(
        qcore::path_from_utf8(startup_launch->path));
    if (!opened.has_value()) {
      qcore::logging::logger::instance().warning(
          "startup document could not be opened read-only: " +
              opened.error().to_string(),
          "qassimz.host.cli");
    }
  }

  // Crash-recovery notice (Shell crash dialog): three bridge
  // handlers over the dump directory resolved above. Every
  // handler always succeeds with a flat payload — the UI
  // branches on the boolean, and the dump path never crosses
  // the bridge in either direction.
  {
    struct crash_notice_session {
      bool suppressed = false;
    };
    auto session = std::make_shared<crash_notice_session>();
    const std::uint16_t primary_language = static_cast<std::uint16_t>(
        PRIMARYLANGID(::GetUserDefaultUILanguage()));
    const auto registered_get = app_host->register_handler(
        "host.get_crash_notice",
        [session, dumps = dump_directory.value(),
         app_data = data_directory.value(), primary_language](
            const qcore::host::json_value& /*payload*/) {
          // No handler throws: any failure degrades to the
          // no-notice payload, and the UI branches on the boolean.
          try {
            bool present = false;
            std::uint32_t unacknowledged = 0;
            std::string language =
                qassimz::host_app::language_from_primary(primary_language);
            if (!session->suppressed) {
              const auto state = qassimz::host_app::read_crash_notice(
                  dumps, app_data, primary_language);
              if (state.has_value()) {
                present = state.value().present;
                unacknowledged = state.value().unacknowledged;
                language = state.value().language;
              } else {
                qcore::logging::logger::instance().warning(
                    "crash notice could not be read: " +
                        state.error().message,
                    "qassimz.host.crash_notice");
              }
            }
            return qcore::result<qcore::host::json_value>::ok(
                qcore::host::json_value::object(
                    {{"present", qcore::host::json_value::boolean(present)},
                     {"unacknowledged",
                      qcore::host::json_value::integer(
                          static_cast<std::int64_t>(unacknowledged))},
                     {"language",
                      qcore::host::json_value::string(language)}}));
          } catch (...) {
            return qcore::result<qcore::host::json_value>::ok(
                qcore::host::json_value::object(
                    {{"present", qcore::host::json_value::boolean(false)},
                     {"unacknowledged",
                      qcore::host::json_value::integer(0)},
                     {"language",
                      qcore::host::json_value::string(
                          qassimz::host_app::language_from_primary(
                              primary_language))}}));
          }
        },
        qcore::host::validate_empty_payload);
    const auto registered_open = app_host->register_handler(
        "host.open_crash_folder",
        [dumps = dump_directory.value()](
            const qcore::host::json_value& /*payload*/) {
          bool opened = false;
          try {
            SHELLEXECUTEINFOW info{};
            info.cbSize = sizeof(info);
            info.fMask = SEE_MASK_ASYNCOK;
            info.lpVerb = L"open";
            info.lpFile = dumps.c_str();
            info.nShow = SW_SHOWNORMAL;
            opened = ::ShellExecuteExW(&info) != FALSE;
            if (!opened) {
              qcore::logging::logger::instance().warning(
                  "crash folder could not be opened",
                  "qassimz.host.crash_notice");
            }
          } catch (...) {
            opened = false;
          }
          return qcore::result<qcore::host::json_value>::ok(
              qcore::host::json_value::object(
                  {{"opened",
                    qcore::host::json_value::boolean(opened)}}));
        },
        qcore::host::validate_empty_payload);
    const auto registered_ack = app_host->register_handler(
        "host.ack_crash_notice",
        [session, app_data = data_directory.value()](
            const qcore::host::json_value& /*payload*/) {
          bool acknowledged = false;
          try {
            const auto acked =
                qassimz::host_app::acknowledge_crash_notice(app_data);
            acknowledged = acked.has_value();
            if (!acknowledged) {
              // The marker could not be written: log it and
              // suppress the notice for this session only, so the
              // dialog never loops on an unwritable marker.
              session->suppressed = true;
              qcore::logging::logger::instance().warning(
                  "crash notice could not be acknowledged: " +
                      acked.error().message,
                  "qassimz.host.crash_notice");
            }
          } catch (...) {
            session->suppressed = true;
            acknowledged = false;
          }
          return qcore::result<qcore::host::json_value>::ok(
              qcore::host::json_value::object(
                  {{"acknowledged",
                    qcore::host::json_value::boolean(acknowledged)}}));
        },
        qcore::host::validate_empty_payload);
    if (!registered_get.has_value() || !registered_open.has_value() ||
        !registered_ack.has_value()) {
      qcore::logging::logger::instance().warning(
          "crash notice handlers could not be registered",
          "qassimz.host.crash_notice");
    }
  }
  // This request is empty and never forwards renderer text as a path.
  const auto preview_registered = app_host->register_handler(
      "host.select_first_frame",
      [host_cell](const qcore::host::json_value&) {
        using result_type = qcore::result<qcore::host::json_value>;
        if (*host_cell == nullptr) {
          return result_type::err(qcore::make_error(qcore::errors::kInternal,
              "host is not ready", "first-frame-picker"));
        }
        const auto started = (*host_cell)->queue_first_frame_picker([host_cell] {
          return choose_preview_file(**host_cell);
        });
        if (!started.has_value()) {
          return result_type::err(started.error());
        }
        return result_type::ok(qcore::host::json_value::object(
            {{"queued", qcore::host::json_value::boolean(true)}}));
      }, qcore::host::validate_empty_payload);
  if (!preview_registered.has_value()) {
    qcore::logging::logger::instance().warning("first-frame picker could not be registered",
                                               "qassimz.host.first_frame");
  }
  if (frame_smoke) {
    const auto start_smoke = app_host->register_handler(
        "host.selftest_first_frame",
        [host_cell, clip = frame_smoke->clip](const qcore::host::json_value&) {
          using result_type = qcore::result<qcore::host::json_value>;
          if (*host_cell == nullptr) {
            return result_type::ok(qcore::host::json_value::object(
                {{"queued", qcore::host::json_value::boolean(false)}}));
          }
          const auto started = (*host_cell)->request_first_frame(clip);
          return result_type::ok(qcore::host::json_value::object(
              {{"queued", qcore::host::json_value::boolean(started.has_value())}}));
        }, qcore::host::validate_empty_payload);
    const auto finish_smoke = app_host->register_handler(
        "host.selftest_first_frame_verdict",
        [host_cell, marker = frame_smoke->result](const qcore::host::json_value& payload) {
          using result_type = qcore::result<qcore::host::json_value>;
          const auto& fields = payload.as_object();
          if (fields.size() != 2U || fields[0].first != "passed" ||
              !fields[0].second.is_boolean() || fields[1].first != "reason" ||
              !fields[1].second.is_string() || fields[1].second.as_string().size() > 200U ||
              *host_cell == nullptr) {
            return result_type::err(qcore::make_error(qcore::errors::kInvalidArgument,
                "invalid first-frame smoke verdict", "first-frame-smoke"));
          }
          {
            std::ofstream result(marker, std::ios::binary | std::ios::trunc);
            if (fields[0].second.as_boolean()) {
              result << "PASS\n";
            } else {
              result << "FAIL " << fields[1].second.as_string() << '\n';
            }
          }
          (void)(*host_cell)->request_shutdown();
          return result_type::ok(qcore::host::json_value::object({}));
        });
    if (!start_smoke.has_value() || !finish_smoke.has_value()) {
      return qcore::host::kExitStartupFailure;
    }
  }
  // Pending-activation bridge handlers (ORDER 54 Stage 1 PR 3): mirror the
  // crash-notice pattern — empty payload validator, never throw, flat
  // five-field object with no arrays.
  {
    const auto registered_pending = app_host->register_handler(
        "host.get_pending_document",
        [host_cell](const qcore::host::json_value& /*payload*/) {
          try {
            qcore::host::host* const host_ptr = *host_cell;
            const qcore::host::pending_document doc =
                host_ptr != nullptr ? host_ptr->pending_document_state()
                                    : qcore::host::pending_document{};
            return qcore::result<qcore::host::json_value>::ok(
                qcore::host::document_open_payload(doc));
          } catch (...) {
            return qcore::result<qcore::host::json_value>::ok(
                qcore::host::document_open_payload(
                    qcore::host::pending_document{}));
          }
        },
        qcore::host::validate_empty_payload);
    const auto registered_ack_doc = app_host->register_handler(
        "host.ack_document_open",
        [host_cell](const qcore::host::json_value& /*payload*/) {
          bool acknowledged = false;
          try {
            qcore::host::host* const host_ptr = *host_cell;
            if (host_ptr != nullptr) {
              acknowledged = host_ptr->ack_pending_document();
            }
          } catch (...) {
            acknowledged = false;
          }
          return qcore::result<qcore::host::json_value>::ok(
              qcore::host::json_value::object(
                  {{"acknowledged",
                    qcore::host::json_value::boolean(acknowledged)}}));
        },
        qcore::host::validate_empty_payload);
    const auto registered_open_doc = app_host->register_handler(
        "host.open_document",
        [host_cell](const qcore::host::json_value& payload) {
          try {
            qcore::host::host* const host_ptr = *host_cell;
            if (host_ptr == nullptr) {
              return qcore::result<qcore::host::json_value>::ok(
                  qassimz::host_app::make_worker_failed_reply(
                      qcore::errors::kInternal));
            }
            const std::string request_json = payload.to_string();
            std::vector<std::uint8_t> request_bytes(request_json.begin(),
                                                    request_json.end());
            const qcore::result<std::vector<std::uint8_t>> reply =
                host_ptr->call_worker_sync(
                    "image.open_document", std::move(request_bytes),
                    qassimz::host_app::kOpenDocumentWorkerTimeout);
            if (!reply.has_value()) {
              return qcore::result<qcore::host::json_value>::ok(
                  qassimz::host_app::make_worker_failed_reply(
                      reply.error().code));
            }
            const std::string reply_text(reply.value().begin(),
                                         reply.value().end());
            auto parsed = qcore::json::parse(reply_text);
            if (!parsed.has_value() || !parsed.value().is_object()) {
              return qcore::result<qcore::host::json_value>::ok(
                  qassimz::host_app::make_worker_failed_reply(
                      qcore::errors::kInternal));
            }
            return qcore::result<qcore::host::json_value>::ok(
                std::move(parsed).take_value());
          } catch (...) {
            return qcore::result<qcore::host::json_value>::ok(
                qassimz::host_app::make_worker_failed_reply(
                    qcore::errors::kInternal));
          }
        },
        qassimz::host_app::validate_open_document_request);
    if (!registered_pending.has_value() || !registered_ack_doc.has_value() ||
        !registered_open_doc.has_value()) {
      qcore::logging::logger::instance().warning(
          "activation bridge handlers could not be registered",
          "qassimz.host.activation");
    }
  }
  // app.get_state (UI-to-engine contract, APP-1): the Home screen's single
  // snapshot of the application state. Every field is read from what the host
  // already exposes - current_state(), storage_status(), worker_status() - so
  // this adds a bridge type, not engine API. Empty payload validator, no
  // throw, flat five-field object with no arrays (see app_state.hpp).
  {
    const auto registered_state = app_host->register_handler(
        std::string(qassimz::host_app::kAppGetStateRequestType),
        [host_cell](const qcore::host::json_value& /*payload*/) {
          qassimz::host_app::app_state_snapshot snapshot;
          try {
            const qcore::host::host* const host_ptr = *host_cell;
            if (host_ptr != nullptr) {
              snapshot.lifecycle = std::string(
                  qcore::host::lifecycle_state_name(host_ptr->current_state()));
              const qcore::host::host_storage_status storage =
                  host_ptr->storage_status();
              snapshot.storage_enabled = storage.enabled;
              snapshot.storage_degraded = storage.degraded;
              snapshot.storage_notes =
                  qassimz::host_app::join_storage_notes(storage.notes);
              const qcore::host::host_worker_status worker =
                  host_ptr->worker_status();
              snapshot.worker_enabled = worker.enabled;
              snapshot.worker_state = worker.state;
              snapshot.worker_restart_count = worker.restart_count;
              snapshot.worker_degraded = worker.degraded;
              snapshot.worker_failure_reason = worker.failure_reason;
              snapshot.worker_last_error = worker.last_error;
              snapshot.worker_dropped_log_lines = worker.dropped_log_lines;
            }
          } catch (...) {
            // No handler throws: a failed read leaves the snapshot at its
            // defaults, whose lifecycle is the named "unknown" absence.
            snapshot = qassimz::host_app::app_state_snapshot{};
          }
          return qcore::result<qcore::host::json_value>::ok(
              qassimz::host_app::app_state_payload(snapshot));
        },
        qcore::host::validate_empty_payload);
    if (!registered_state.has_value()) {
      qcore::logging::logger::instance().warning(
          "app.get_state could not be registered",
          "qassimz.host.app_state");
    }
  }
  // Home screen: the recent-project list (home.list_recent and
  // home.remove_recent). The store borrows the host's own database
  // connection: bridge handlers run on the UI thread, which is the
  // thread the storage runtime is confined to, so no second connection
  // and no second writer is opened. Storage disabled is the embedder
  // case, not the shipped app; the list is then empty and a remove
  // reports false, which the UI renders the same way as "no recents".
  {
    auto recent = std::make_shared<qassimz::host_app::recent_projects>(
        app_host->database());
    if (app_host->database() == nullptr) {
      qcore::logging::logger::instance().warning(
          "storage is disabled: the recent-project list stays empty",
          "qassimz.host.recent");
    }
    const auto registered_recent_list = app_host->register_handler(
        "home.list_recent",
        [recent](const qcore::host::json_value& payload) {
          using reply = qcore::result<qcore::host::json_value>;
          try {
            qassimz::host_app::list_recent_request request;
            if (!qassimz::host_app::read_list_recent_request(payload,
                                                             request)) {
              return reply::err(qcore::make_error(
                  qcore::errors::kInvalidArgument,
                  "home.list_recent payload is not the documented shape",
                  "qassimz.host.recent"));
            }
            const qcore::result<qassimz::host_app::recent_project_page> page =
                recent->list(request.cursor, request.limit);
            if (!page.has_value()) {
              qcore::logging::logger::instance().warning(
                  "the recent-project list could not be read: " +
                      page.error().message,
                  "qassimz.host.recent");
              return reply::err(page.error());
            }
            return reply::ok(
                qassimz::host_app::make_list_recent_reply(page.value()));
          } catch (...) {
            return reply::err(qcore::make_error(
                qcore::errors::kInternal,
                "home.list_recent failed unexpectedly",
                "qassimz.host.recent"));
          }
        },
        qassimz::host_app::validate_list_recent_request);
    const auto registered_recent_remove = app_host->register_handler(
        "home.remove_recent",
        [recent](const qcore::host::json_value& payload) {
          using reply = qcore::result<qcore::host::json_value>;
          try {
            qassimz::host_app::remove_recent_request request;
            if (!qassimz::host_app::read_remove_recent_request(payload,
                                                               request)) {
              return reply::err(qcore::make_error(
                  qcore::errors::kInvalidArgument,
                  "home.remove_recent payload is not the documented shape",
                  "qassimz.host.recent"));
            }
            const qcore::result<bool> removed =
                recent->remove(request.project_id);
            if (!removed.has_value()) {
              qcore::logging::logger::instance().warning(
                  "a recent project could not be removed: " +
                      removed.error().message,
                  "qassimz.host.recent");
              return reply::err(removed.error());
            }
            return reply::ok(
                qassimz::host_app::make_remove_recent_reply(removed.value()));
          } catch (...) {
            return reply::err(qcore::make_error(
                qcore::errors::kInternal,
                "home.remove_recent failed unexpectedly",
                "qassimz.host.recent"));
          }
        },
        qassimz::host_app::validate_remove_recent_request);
    if (!registered_recent_list.has_value() ||
        !registered_recent_remove.has_value()) {
      qcore::logging::logger::instance().warning(
          "recent-project bridge handlers could not be registered",
          "qassimz.host.recent");
    }
  }
  // REG-197: the previous exit. The teardown watchdog terminates the process
  // without unwinding anything, so the record it writes is the only account
  // of it; without this the user sees the window vanish and the next start
  // says nothing at all. Reported once (the record is consumed on read) and
  // before the degradation box, because it explains the previous run rather
  // than this one.
  if (const std::optional<qcore::host::teardown_failure_record> previous =
          app_host->take_teardown_failure_record();
      previous.has_value()) {
    qcore::logging::logger::instance().warning(
        "the previous exit was terminated by the teardown watchdog (step " +
            previous->step + ", exit code " +
            std::to_string(previous->exit_code) + ")",
        "qassimz.host.teardown");
    const std::string message =
        "QASSIMZ Host did not close cleanly last time.\n\n"
        "Shutdown stopped responding at step \"" +
        previous->step + "\" and the process was ended (exit code " +
        std::to_string(previous->exit_code) +
        ").\n\nThe window's last position may not have been saved.";
    if (!headless_smoke) {
      report_message(message, MB_ICONWARNING,
                     static_cast<HWND>(app_host->window_handle()));
    }
  }

  // Degraded features are visible at startup (Phase 06 Steps 1
  // and 2): the host runs with the affected feature disabled, and
  // the user sees exactly what is degraded before the window
  // opens. One warning box listing storage notes and the worker
  // state, then run() as normal — never a silent fallback.
  const qcore::host::host_storage_status storage_status =
      app_host->storage_status();
  const qcore::host::host_worker_status worker_status =
      app_host->worker_status();
  const bool worker_degraded =
      worker_status.enabled &&
      (worker_status.degraded ||
       (worker_status.state != "running" &&
        !worker_status.last_error.empty()));
  if (storage_status.degraded || worker_degraded) {
    std::string message = "QASSIMZ Host is running degraded:\n";
    for (const std::string& note : storage_status.notes) {
      message += "\n- storage: " + note;
    }
    if (worker_degraded) {
      message += "\n- worker: " + worker_status.state + " (restarts: " +
                 std::to_string(worker_status.restart_count) + ")";
      if (!worker_status.failure_reason.empty()) {
        message += ": " + worker_status.failure_reason;
      } else if (!worker_status.last_error.empty()) {
        message += ": " + worker_status.last_error;
      }
    }
    // D-09: the startup box shares the one-box guard: its nested
    // loop can deliver a running degradation, which must queue
    // behind this box instead of raising a second one.
    box_state->showing = true;
    if (headless_smoke) {
      qcore::logging::logger::instance().warning(
          "startup degradation during the first-frame smoke: " + message,
          "qassimz.host.first_frame");
    } else {
      report_message(message, MB_ICONWARNING,
                     static_cast<HWND>(app_host->window_handle()));
    }
    box_state->showing = false;
    if (!box_state->queued.empty()) {
      const std::string queued = box_state->queued;
      box_state->queued.clear();
      show_degradation_box(queued);
    }
  }
  return app_host->run();
}
