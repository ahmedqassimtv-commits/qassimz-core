// apps/fontdraft/src/main.cpp — FontDraft, the fonts app (ORDER 66 Stage B).
//
// Thin by design, like apps/qassimz-host: harden DLL loading -> resolve the
// data root -> install the crash handler -> host::create -> register the two
// font payload handlers -> host.run().
//
// The https side lives HERE, not in the engine (ORDER 66 section 6.2): this
// process fetches the published index from the library base URL with WinHTTP,
// writes it into the app's cache directory, and hands qcore-fonts a local
// path through the ordinary file_source. An https URL is not fetchable from
// inside the engine, and the engine has no HTTP client on purpose.
//
// Activation (serving the font bytes to the page and registering them with
// the OS) is Stage C; this app shows the library, the licence and the
// excluded list.

#include <windows.h>
// SHGetKnownFolderPath + FOLDERID_LocalAppData (shlobj) and CoTaskMemFree
// (objbase): WIN32_LEAN_AND_MEAN keeps both out of windows.h, and the data
// root is resolved through the known-folder API rather than the
// LOCALAPPDATA environment variable, which the launching process controls.
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <winhttp.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <span>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "fonts_activation.hpp"
#include "fonts_bridge.hpp"
#include "ui_staging.hpp"
#include "qcore/fonts/index.hpp"
#include "qcore/fonts/store.hpp"
#include "qcore/host/host.hpp"
#include "qcore/host/security.hpp"
#include "qcore/json/json.hpp"
#include "qcore/logging.hpp"
#include "qcore/security/process_hardening.hpp"

namespace {

namespace fs = std::filesystem;
namespace json = qcore::json;
namespace fontdraft = qassimz::fontdraft;

// The library base URL. The index and every face are addressed from this one
// constant, so the app has exactly one place that names the host. This is the
// interim host (GitHub Pages serving the built library); moving the library to
// files.qassimz.com later is a change to this constant alone.
constexpr const wchar_t* kLibraryBaseUrl =
    L"https://ahmedqassimtv-commits.github.io/qassimz-fonts-library/fonts/";
constexpr const char* kIndexFileName = "index.json";
// The virtual host the font faces are fetched from. The page loads at the UI
// host and pulls each face from here; both are local mappings, and the engine
// carries no HTTP client (ORDER 66 section 6.2).
constexpr const char* kFontsHostUtf8 = "fonts.qassimz.local";
constexpr const char* kFontsBaseUrl = "https://fonts.qassimz.local";

// Downloads `url` into `target` through a temporary file, so a half-written
// index can never be parsed as a complete one. Returns the HTTP status code,
// or 0 when the request itself failed.
unsigned long download_index(const std::wstring& url, const fs::path& target) {
  URL_COMPONENTS parts{};
  parts.dwStructSize = sizeof(parts);
  parts.dwSchemeLength = static_cast<DWORD>(-1);
  parts.dwHostNameLength = static_cast<DWORD>(-1);
  parts.dwUrlPathLength = static_cast<DWORD>(-1);
  parts.dwExtraInfoLength = static_cast<DWORD>(-1);
  if (::WinHttpCrackUrl(url.c_str(), static_cast<DWORD>(url.size()), 0,
                        &parts) == FALSE) {
    return 0;
  }
  // The cracked components are only valid when their lengths are non-zero;
  // /analyze (C6387) is right that an unguarded construction from them could
  // pass a null pointer.
  if (parts.lpszHostName == nullptr || parts.dwHostNameLength == 0 ||
      parts.lpszUrlPath == nullptr) {
    return 0;
  }
  const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
  const std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);

  HINTERNET session = ::WinHttpOpen(
      L"FontDraft/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (session == nullptr) {
    return 0;
  }
  unsigned long status = 0;
  HINTERNET connect = ::WinHttpConnect(session, host.c_str(), parts.nPort, 0);
  if (connect != nullptr) {
    HINTERNET request = ::WinHttpOpenRequest(
        connect, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (request != nullptr) {
      if (::WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                               WINHTTP_NO_REQUEST_DATA, 0, 0, 0) != FALSE &&
          ::WinHttpReceiveResponse(request, nullptr) != FALSE) {
        DWORD size = sizeof(status);
        ::WinHttpQueryHeaders(request,
                              WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                              WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                              WINHTTP_NO_HEADER_INDEX);
        if (status == 200) {
          const fs::path temporary = target.string() + ".part";
          std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
          bool wrote = out.good();
          DWORD available = 0;
          do {
            if (::WinHttpQueryDataAvailable(request, &available) == FALSE) {
              wrote = false;
              break;
            }
            if (available == 0) {
              break;
            }
            std::string chunk(available, '\0');
            DWORD read = 0;
            if (::WinHttpReadData(request, chunk.data(), available, &read) == FALSE) {
              wrote = false;
              break;
            }
            out.write(chunk.data(), static_cast<std::streamsize>(read));
          } while (available > 0);
          out.close();
          if (wrote && out.good()) {
            std::error_code ignored;
            fs::rename(temporary, target, ignored);
            if (ignored) {
              fs::remove(temporary, ignored);
              status = 0;
            }
          } else {
            std::error_code ignored;
            fs::remove(temporary, ignored);
            status = 0;
          }
        }
      }
      ::WinHttpCloseHandle(request);
    }
    ::WinHttpCloseHandle(connect);
  }
  ::WinHttpCloseHandle(session);
  return status;
}

// Fetches one font file into the store: the cache is asked first, and only a
// miss goes to the network. font_store::put hashes the bytes, so a corrupted
// or substituted download is refused there rather than served.
bool ensure_font_cached(qcore::fonts::font_store& store,
                        const qcore::fonts::font_entry& font,
                        const fs::path& cache_directory) {
  if (store.read(font.sha256).has_value()) {
    return true;
  }
  const fs::path temporary = cache_directory / (font.sha256 + ".download");
  const std::wstring url =
      std::wstring(kLibraryBaseUrl) + std::wstring(font.file.begin(), font.file.end());
  const unsigned long status = download_index(url, temporary);
  bool stored = false;
  if (status == 200) {
    std::ifstream in(temporary, std::ios::binary);
    const std::vector<char> raw((std::istreambuf_iterator<char>(in)),
                                std::istreambuf_iterator<char>());
    const std::span<const std::uint8_t> bytes(
        reinterpret_cast<const std::uint8_t*>(raw.data()), raw.size());
    stored = store.put(font.sha256, bytes).has_value();
  }
  std::error_code ignored;
  fs::remove(temporary, ignored);
  return stored;
}

// The loaded library, shared by both handlers. Refreshed once at startup;
// a later refresh replaces the whole snapshot (index_snapshot is immutable
// once built).
struct library_state {
  std::mutex guard;
  std::shared_ptr<const qcore::fonts::index_snapshot> snapshot;
  std::string loaded_from;
  std::string last_error;
};

// Reads the cached index and parses it. On any failure the state keeps the
// previous snapshot (if any) and records why, so the panel can say what
// happened instead of showing an empty library with no reason.
void load_index(library_state& state, const fs::path& cached) {
  std::ifstream in(cached, std::ios::binary);
  if (!in.good()) {
    std::lock_guard<std::mutex> lock(state.guard);
    state.last_error = "index not cached yet: " + cached.string();
    return;
  }
  std::string text((std::istreambuf_iterator<char>(in)),
                   std::istreambuf_iterator<char>());
  auto parsed = qcore::fonts::parse_index(text);
  std::lock_guard<std::mutex> lock(state.guard);
  if (!parsed.has_value()) {
    state.last_error = parsed.error().to_string();
    return;
  }
  state.snapshot =
      std::make_shared<const qcore::fonts::index_snapshot>(std::move(parsed).take_value());
  state.loaded_from = cached.string();
  state.last_error.clear();
}

std::string payload_string(const json::value& payload, const char* key) {
  const json::value* found = payload.find(key);
  if (found == nullptr || !found->is_string()) {
    return std::string();
  }
  return found->as_string();
}

std::size_t payload_limit(const json::value& payload, std::size_t fallback) {
  const json::value* found = payload.find("limit");
  if (found == nullptr) {
    return fallback;
  }
  auto as_int = found->as_integer();
  if (!as_int.has_value()) {
    return fallback;
  }
  const std::int64_t value = as_int.value();
  if (value <= 0) {
    return fallback;
  }
  constexpr std::int64_t kMaxPage = 64;
  return static_cast<std::size_t>(value > kMaxPage ? kMaxPage : value);
}

// Both handlers answer with a structured object and never return a bridge
// error: a page that gets `{"error": "..."}` can tell the user what is
// wrong, where a handler_failed code tells them nothing.
qcore::result<json::value> answer(const std::string& payload_text) {
  auto parsed = json::parse(payload_text);
  if (!parsed.has_value()) {
    return qcore::result<json::value>::ok(json::value::object({}));
  }
  return qcore::result<json::value>::ok(std::move(parsed).take_value());
}

json::value error_object(const std::string& message) {
  json::value::object_type out;
  out.emplace_back("error", json::value::string(message));
  return json::value::object(std::move(out));
}

// A missing WebView2 Runtime would otherwise leave nothing on screen: the
// window never appears, and the logger's console and debugger sinks are
// invisible to somebody who started the exe from Explorer. The floor comes
// from the host's own constant, so this text cannot drift from the version
// webview.cpp actually enforces.
void report_runtime_missing() {
  const qcore::host::runtime_version& floor =
      qcore::host::kMinimumRuntimeVersion;
  const std::wstring version =
      std::to_wstring(floor.major) + L"." + std::to_wstring(floor.minor) +
      L"." + std::to_wstring(floor.build) + L"." +
      std::to_wstring(floor.patch);
  const std::wstring text =
      L"FontDraft needs the Microsoft Edge WebView2 Runtime, version " +
      version +
      L" or newer, and this machine does not have it.\n\n"
      L"Install the Runtime from "
      L"https://developer.microsoft.com/microsoft-edge/webview2/\n"
      L"and start FontDraft again.";
  ::MessageBoxW(nullptr, text.c_str(), L"FontDraft", MB_ICONERROR | MB_OK);
}

// Wide text for the UTF-8 facts the host hands over. Only used to put the
// reason on a message box; a string that cannot be converted is shown as a
// marker rather than as mojibake.
std::wstring widen_utf8(const std::string& text) {
  if (text.empty()) {
    return {};
  }
  const int needed = ::MultiByteToWideChar(CP_UTF8, 0, text.data(),
                                           static_cast<int>(text.size()),
                                           nullptr, 0);
  if (needed <= 0) {
    return L"<unrepresentable>";
  }
  std::wstring out(static_cast<std::size_t>(needed), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, text.data(),
                        static_cast<int>(text.size()), out.data(), needed);
  return out;
}

// One line of Arabic under the English block. Written with \u escapes so the
// text does not depend on how a compiler reads this file's encoding.
constexpr wchar_t kUiFailureArabic[] =
    L"\u062A\u0639\u0630\u0631 \u062A\u062D\u0645\u064A\u0644 \u0648\u0627"
    L"\u062C\u0647\u0629 FontDraft. \u0631\u0627\u062C\u0639 \u0645\u0644\u0641 "
    L"\u0627\u0644\u0633\u062C\u0644 \u0627\u0644\u0645\u0630\u0643\u0648\u0631 "
    L"\u0623\u0639\u0644\u0627\u0647.";

// The panel-failure dialog. A message box is drawn by this process, so it
// still appears when the web content cannot load at all - the case the HTML
// fallback page structurally cannot cover, because that page is served from
// the same folder and the same virtual host that just failed.
void show_ui_failure_dialog(const wchar_t* headline, const std::string& reason,
                            const std::string& ui_folder,
                            const std::string& ui_source,
                            const std::string& path_verdict,
                            const std::string& log_file) {
  std::wstring text = headline;
  text += L"\n\nReason: ";
  text += widen_utf8(reason);
  text += L"\nUI folder served: ";
  text += widen_utf8(ui_folder);
  if (!ui_source.empty()) {
    text += L"\nUI source folder: ";
    text += widen_utf8(ui_source);
  }
  text += L"\nPath check: ";
  text += widen_utf8(path_verdict);
  text += L"\nLog file: ";
  text += widen_utf8(log_file);
  text += L"\n\n";
  text += kUiFailureArabic;
  ::MessageBoxW(nullptr, text.c_str(), L"FontDraft", MB_ICONERROR | MB_OK);
}

// The host calls this once, from its UI thread, when the first navigation
// fails. The facts are the host's; this only chooses the words.
void report_ui_load_failure(const qcore::host::ui_load_failure& failure) {
  std::string reason = "the first navigation to ";
  reason += failure.home_url;
  reason += " failed (browser error ";
  reason += failure.web_error_status;
  reason += ", ";
  reason += failure.web_error_status_name;
  reason += ")";
  show_ui_failure_dialog(
      L"FontDraft opened its window but could not load its interface.", reason,
      failure.ui_folder, failure.ui_source, failure.path_verdict,
      failure.log_file);
}

}  // namespace

int WINAPI wWinMain(_In_ HINSTANCE /*instance*/, _In_opt_ HINSTANCE /*prev_instance*/,
                    _In_ PWSTR /*command_line*/, _In_ int /*show_command*/) {
  const auto hardened = qcore::security::harden_dll_loading(
      qcore::security::dll_search_scope::system32_and_application_dir);
  if (!hardened.has_value()) {
    return qcore::host::kExitStartupFailure;
  }

  PWSTR local_app_data = nullptr;
  if (::SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local_app_data) != S_OK) {
    return qcore::host::kExitStartupFailure;
  }
  const fs::path data_root =
      fs::path(local_app_data) / L"QASSIMZ.FontDraft";
  ::CoTaskMemFree(local_app_data);

  // A startup failure happens before any window exists, so the trace has to
  // reach a file: the logger's default sinks are the console and the
  // debugger, neither of which a double-click shows. Set before the logger is
  // first used, which is the only moment the option is read.
  // Kept outside the block: the host puts this path on the fallback page so
  // a failed start tells the user where the trace is.
  const fs::path log_file = data_root / L"logs" / L"fontdraft.log";
  // The folder the archive was unpacked into. From here on it is only the
  // SOURCE of the panel: the assets are copied into the data folder and
  // served from there (ui_staging.hpp has the whole reason).
  const qcore::result<fs::path> ui_source_result =
      qcore::host::resolve_ui_folder();
  {
    std::error_code log_directory_error;
    fs::create_directories(data_root / L"logs", log_directory_error);
    qcore::logging::logger_options log_options;
    log_options.file_path = log_file;
    // A second, best-effort copy next to the executable: the user already
    // has that folder open when something goes wrong, and the data folder is
    // four levels deep. A read-only install location just means no mirror.
    if (ui_source_result.has_value()) {
      log_options.mirror_file_path =
          ui_source_result.value().parent_path() / L"fontdraft.log";
    }
    qcore::logging::logger::set_instance_options(log_options);
  }

  // The panel is copied out of the extracted folder into the app's own data
  // folder, verified, and served from there. The owner's machine is the
  // reason: his archive sat in OneDrive under an Arabic Documents folder, the
  // virtual-host mapping was accepted, and every navigation from it failed.
  const fs::path ui_source =
      ui_source_result.has_value() ? ui_source_result.value() : fs::path();
  const qassimz::fontdraft::ui_path_report ui_path_report =
      qassimz::fontdraft::classify_ui_path(ui_source);
  const std::string ui_path_verdict =
      qassimz::fontdraft::ui_path_verdict(ui_path_report);
  const fs::path ui_destination = data_root / L"ui";
  const std::string ui_source_text = qassimz::fontdraft::path_to_utf8(ui_source);
  const std::string ui_destination_text =
      qassimz::fontdraft::path_to_utf8(ui_destination);
  qcore::logging::logger::instance().info(
      "ui source classified", "fontdraft.ui",
      {{"ui_source", ui_source_text}, {"verdict", ui_path_verdict}});

  const auto staged =
      qassimz::fontdraft::stage_ui_assets(ui_source, ui_destination);
  if (!staged.has_value()) {
    qcore::logging::logger::instance().error(
        "the panel could not be staged: " + staged.error().to_string(),
        "fontdraft.ui");
    show_ui_failure_dialog(
        L"FontDraft could not prepare its interface, so it cannot start.",
        staged.error().to_string(), ui_destination_text, ui_source_text,
        ui_path_verdict, qassimz::fontdraft::path_to_utf8(log_file));
    return qcore::host::kExitStartupFailure;
  }
  qcore::logging::logger::instance().info(
      "panel staged", "fontdraft.ui",
      {{"ui_folder", ui_destination_text},
       {"ui_source", ui_source_text},
       {"files", std::to_string(staged.value().files)},
       {"bytes", std::to_string(staged.value().bytes)},
       {"verdict", ui_path_verdict}});

  // Read every file the panel needs back out of the copy, before anything is
  // mapped to it: if the copy is good and this still fails, the problem is not
  // where the archive was unpacked.
  const auto readable = qassimz::fontdraft::verify_ui_assets_readable(
      ui_destination, qassimz::fontdraft::required_ui_assets());
  if (!readable.has_value()) {
    qcore::logging::logger::instance().error(
        "the staged panel cannot be read back: " +
            readable.error().to_string(),
        "fontdraft.ui");
    show_ui_failure_dialog(
        L"FontDraft copied its interface but could not read it back, so it "
        L"cannot start.",
        readable.error().to_string(), ui_destination_text, ui_source_text,
        ui_path_verdict, qassimz::fontdraft::path_to_utf8(log_file));
    return qcore::host::kExitStartupFailure;
  }

  // Shared rather than a plain local: the activate handler captures it, and a
  // captured std::filesystem::path is copied into the lambda's closure, whose
  // implicit copy constructor the MSVC STL marks noexcept even though the
  // copy can allocate (bugprone-exception-escape, the same false-positive
  // family as qcore-base's result). Copying a shared_ptr neither allocates
  // nor throws.
  const auto cache_directory =
      std::make_shared<const fs::path>(data_root / L"cache");
  std::error_code ignored;
  fs::create_directories(*cache_directory, ignored);
  const fs::path cached_index = *cache_directory / kIndexFileName;

  // Fetch first, then load: a stale cache is better than nothing, so a failed
  // download leaves the previous index in place and the app still opens.
  auto state = std::make_shared<library_state>();
  const unsigned long status =
      download_index(std::wstring(kLibraryBaseUrl) + L"index.json", cached_index);
  if (status != 200) {
    qcore::logging::logger::instance().warning(
        "index download did not return 200 (status " + std::to_string(status) +
            "); using the cached copy if present",
        "fontdraft.library");
  }
  load_index(*state, cached_index);

  // ORDER 66 Stage C: the font store, and the virtual host that serves the
  // faces it materialises. A store that will not open is not fatal: the
  // library still lists, and activation answers with a reason instead.
  std::shared_ptr<qcore::fonts::font_store> store;
  auto opened = qcore::fonts::font_store::open(data_root / L"fonts");
  if (opened.has_value()) {
    store = std::make_shared<qcore::fonts::font_store>(std::move(opened).take_value());
    fs::create_directories(store->served_root(), ignored);
  } else {
    qcore::logging::logger::instance().warning(
        "font store did not open, activation is unavailable: " +
            opened.error().to_string(),
        "fontdraft.store");
  }

  qcore::host::host_options options;
  options.app_id = "QASSIMZ.FontDraft";
  if (store != nullptr) {
    qcore::host::host_folder_mapping faces;
    faces.host = kFontsHostUtf8;
    faces.folder = store->served_root();
    options.webview.asset_hosts.push_back(std::move(faces));
  }
  options.window.title = "FontDraft";
  // Shown on ui/fallback.html when the panel fails to load: the log is the
  // only place the reason is written down.
  options.webview.log_file_path = log_file;
  // The panel is served from the staged copy, and the exe-side folder is only
  // its source. Both paths and the classifier's verdict travel with every
  // report, so a failure names the condition it saw instead of leaving two
  // candidates to argue.
  options.webview.ui_folder = ui_destination;
  options.webview.ui_source_folder = ui_source;
  options.webview.ui_path_verdict = ui_path_verdict;
  options.webview.on_ui_load_failed = [](const qcore::host::ui_load_failure& failure) {
    report_ui_load_failure(failure);
  };
  options.teardown_watchdog_deadline = std::chrono::seconds(15);

  qcore::result<std::unique_ptr<qcore::host::host>> created =
      qcore::host::host::create(options);
  if (!created.has_value()) {
    const int exit_code =
        qcore::host::exit_code_for_startup_error(created.error());
    qcore::logging::logger::instance().error(
        "host startup failed: " + created.error().to_string(), "fontdraft.host");
    if (exit_code == qcore::host::kExitRuntimeMissing) {
      report_runtime_missing();
    }
    return exit_code;
  }
  std::unique_ptr<qcore::host::host> app = std::move(created).take_value();

  const auto families_registered = app->register_handler(
      std::string(qassimz::fontdraft::kFamiliesRequestType),
      [state](const qcore::host::json_value& payload) {
        std::shared_ptr<const qcore::fonts::index_snapshot> snapshot;
        std::string failure;
        {
          std::lock_guard<std::mutex> lock(state->guard);
          snapshot = state->snapshot;
          failure = state->last_error;
        }
        if (snapshot == nullptr) {
          return qcore::result<json::value>::ok(error_object(
              failure.empty() ? std::string("no font library loaded") : failure));
        }
        const std::string cursor = payload_string(payload, "cursor");
        const std::size_t limit =
            payload_limit(payload, qcore::fonts::kDefaultPageSize);
        auto built = qassimz::fontdraft::families_payload(*snapshot, cursor, limit);
        if (!built.has_value()) {
          return qcore::result<json::value>::ok(error_object(built.error().to_string()));
        }
        return answer(built.value());
      });
  if (!families_registered.has_value()) {
    return qcore::host::exit_code_for_startup_error(families_registered.error());
  }

  const auto status_registered = app->register_handler(
      std::string(qassimz::fontdraft::kStatusRequestType),
      [state](const qcore::host::json_value& /*payload*/) {
        std::shared_ptr<const qcore::fonts::index_snapshot> snapshot;
        std::string failure;
        {
          std::lock_guard<std::mutex> lock(state->guard);
          snapshot = state->snapshot;
          failure = state->last_error;
        }
        if (snapshot == nullptr) {
          return qcore::result<json::value>::ok(error_object(
              failure.empty() ? std::string("no font library loaded") : failure));
        }
        auto built = qassimz::fontdraft::status_payload(*snapshot);
        if (!built.has_value()) {
          return qcore::result<json::value>::ok(error_object(built.error().to_string()));
        }
        return answer(built.value());
      });
  if (!status_registered.has_value()) {
    return qcore::host::exit_code_for_startup_error(status_registered.error());
  }

  const auto activate_registered = app->register_handler(
      std::string(qassimz::fontdraft::kActivateRequestType),
      [state, store, cache_directory](const qcore::host::json_value& payload) {
        std::shared_ptr<const qcore::fonts::index_snapshot> snapshot;
        std::string failure;
        {
          std::lock_guard<std::mutex> lock(state->guard);
          snapshot = state->snapshot;
          failure = state->last_error;
        }
        if (snapshot == nullptr) {
          return qcore::result<json::value>::ok(error_object(
              failure.empty() ? std::string("no font library loaded") : failure));
        }
        if (store == nullptr) {
          return qcore::result<json::value>::ok(
              error_object("the font store is not open"));
        }
        const std::string family_id = payload_string(payload, "family_id");
        const auto family = snapshot->families().find(family_id);
        if (family == snapshot->families().end()) {
          return qcore::result<json::value>::ok(
              error_object("unknown family: " + family_id));
        }

        // Materialise every usable face, then hand the payload the served
        // paths. A face that cannot be fetched is absent from the map, and
        // faces_payload reports it as not_served with its reason.
        qassimz::fontdraft::served_paths served;
        for (const auto& slot : family->second.weights) {
          const auto font = snapshot->fonts().find(slot.font_id);
          if (font == snapshot->fonts().end() || font->second.deprecated) {
            continue;
          }
          const auto format = qcore::fonts::parse_format(font->second.format);
          if (!format.has_value()) {
            continue;
          }
          if (!ensure_font_cached(*store, font->second, *cache_directory)) {
            continue;
          }
          if (store->materialise(font->second.sha256, format.value()).has_value()) {
            served.emplace(slot.font_id, font->second.file);
          }
        }

        const fontdraft::asset_origin origin{kFontsBaseUrl};
        auto built = fontdraft::faces_payload(*snapshot, family_id,
                                              origin, served);
        if (!built.has_value()) {
          return qcore::result<json::value>::ok(error_object(built.error().to_string()));
        }
        return answer(built.value());
      });
  if (!activate_registered.has_value()) {
    return qcore::host::exit_code_for_startup_error(activate_registered.error());
  }

  const auto release_registered = app->register_handler(
      std::string(qassimz::fontdraft::kReleaseRequestType),
      [state, store](const qcore::host::json_value& payload) {
        std::shared_ptr<const qcore::fonts::index_snapshot> snapshot;
        {
          std::lock_guard<std::mutex> lock(state->guard);
          snapshot = state->snapshot;
        }
        if (snapshot == nullptr || store == nullptr) {
          return qcore::result<json::value>::ok(json::value::object({}));
        }
        const std::string family_id = payload_string(payload, "family_id");
        const auto family = snapshot->families().find(family_id);
        if (family == snapshot->families().end()) {
          return qcore::result<json::value>::ok(
              error_object("unknown family: " + family_id));
        }
        std::int64_t released = 0;
        for (const auto& slot : family->second.weights) {
          const auto font = snapshot->fonts().find(slot.font_id);
          if (font == snapshot->fonts().end()) {
            continue;
          }
          const auto format = qcore::fonts::parse_format(font->second.format);
          if (!format.has_value()) {
            continue;
          }
          if (store->release(font->second.sha256, format.value()).has_value()) {
            ++released;
          }
        }
        json::value::object_type out;
        out.emplace_back("family", json::value::string(family_id));
        out.emplace_back("released", json::value::integer(released));
        return qcore::result<json::value>::ok(json::value::object(std::move(out)));
      });
  if (!release_registered.has_value()) {
    return qcore::host::exit_code_for_startup_error(release_registered.error());
  }

  return app->run();
}
