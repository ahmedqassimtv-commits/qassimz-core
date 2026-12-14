// qcore::host::webview — the WebView2 adapter (Phase 3, Step 3).
//
// This is the ONLY translation unit that touches WebView2 / COM / Win32
// (isolation rule, §2.1 of the plan). All SDK types come through
// detail/webview2_include.hpp; all HRESULTs are converted at the boundary
// by detail::hresult_to_error() (detail/com_helpers.hpp) — WIL is used for
// RAII COM pointers ONLY, its throwing helpers are never used (§2.2).
//
// Threading: one UI thread, STA. Every WebView2 call happens on the UI
// thread; create() starts an ASYNC chain and never blocks waiting for it
// (the completion handlers run on this same STA thread, so blocking would
// deadlock). Readiness is signalled via webview_options::on_ready, failure
// via webview_options::on_startup_failed.
//
// Callback lifetime: every Microsoft::WRL::Callback below captures `this`.
// That is safe because (a) the completion handlers are one-shot —
// WebView2 releases them after they fire; (b) the event handlers are
// removed in close() before the controller is closed and the com_ptrs are
// released; (c) every handler checks closed_ first, so a callback that
// fires after close() (object still alive) is a no-op; and (d) the two
// one-shot creation completions also capture the shared alive_ flag,
// which release_resources() clears before anything else: a completion
// delivered after the adapter is destroyed sees !*alive and releases
// what WebView2 handed it without touching the adapter. (d) is what
// covers a host destroyed while async startup is still pending —
// closed_ alone cannot, because it lives inside the freed object
// (run #178 asan). The host still closes the webview explicitly in
// ~host, while the window is alive, so teardown runs in a defined
// place. Each capture site carries a short comment pointing here.
//
// No exceptions cross a COM boundary: every callback is noexcept and wraps
// its body in try/catch(...) (log and swallow). Messages are data only —
// never eval, never script injection from C++ (§7 rule 12).
//
// Security rules (§7) enforced here: see the rule -> location mapping in
// the Step 3 report; each enforcement site is marked with its rule number.
#include "qcore/host/webview.hpp"

#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "detail/com_helpers.hpp"
#include "detail/log_best_effort.hpp"
#include "detail/ui_asset.hpp"
#include "detail/utf8.hpp"
#include "detail/webview2_include.hpp"
#include "qcore/error.hpp"
#include "qcore/host/recovery.hpp"
#include "qcore/host/security.hpp"
#include "qcore/logging.hpp"
#include "qcore/result.hpp"
#include "qcore/security/process_hardening.hpp"

namespace qcore::host {
namespace {

// Log source tag for every record from this file (§3.1).
constexpr std::string_view kLogSource = "host.webview";

// Dark background #1D1D1D — opaque, matching the
// window-class background. COREWEBVIEW2_COLOR is {A, R, G, B}. Set on the
// controller BEFORE the first navigation (Zero White Flash, §5.1/§5.5).
constexpr COREWEBVIEW2_COLOR kDarkBackground{255, 0x1D, 0x1D, 0x1D};

// The mapped UI origin, built from the policy (never hard-coded here).
std::string home_url(const security_policy& policy) {
  return mapped_origin(policy) + "/";
}

// The document the host actually loads. A virtual-host mapping serves files
// from a folder; it does not resolve a directory to index.html the way a web
// server does, so a navigation to the folder root asks for a directory and
// WebView2 answers it with a generic failure and no specific status. The
// first navigation therefore names the file.
std::string home_document_url(const security_policy& policy) {
  return home_url(policy) + "index.html";
}

// Name of the safe-fallback page under ui_folder (§6.4).
constexpr std::wstring_view kFallbackFileName = L"fallback.html";

// Percent-encodes everything outside the RFC 3986 unreserved set, so a
// resolved path (which may hold spaces or non-ASCII) can travel in the
// fallback page's query string. UTF-8 bytes go out as %XX, which is what
// the page's URLSearchParams decodes back.
std::string percent_encode(std::string_view text) {
  constexpr std::string_view kHex = "0123456789ABCDEF";
  std::string out;
  out.reserve(text.size());
  for (const char raw : text) {
    const auto ch = static_cast<unsigned char>(raw);
    const bool unreserved =
        (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
        (ch >= '0' && ch <= '9') || ch == '-' || ch == '.' || ch == '_' ||
        ch == '~';
    if (unreserved) {
      out.push_back(static_cast<char>(ch));
      continue;
    }
    out.push_back('%');
    out.push_back(kHex[static_cast<std::size_t>(ch) >> 4]);
    out.push_back(kHex[static_cast<std::size_t>(ch) & 0x0FU]);
  }
  return out;
}

// The facts the fallback page prints: the folder the host resolved, the URL
// it navigated to, the app's log file, and whether index.html was readable
// at that moment. Measured here, never assumed by the page.
// The browser's own name for a navigation error, so a log line reads
// "web_error_status=16 web_error_status_name=HOST_NAME_NOT_RESOLVED" instead
// of a bare number. The values are the COREWEBVIEW2_WEB_ERROR_STATUS members
// of the pinned SDK (1.0.4370.26); an unknown value keeps its number and says
// so, so a newer runtime never prints a wrong name.
std::string web_error_status_name(COREWEBVIEW2_WEB_ERROR_STATUS status) {
  switch (status) {
    case COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN:
      return "UNKNOWN";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_COMMON_NAME_IS_INCORRECT:
      return "CERTIFICATE_COMMON_NAME_IS_INCORRECT";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_EXPIRED:
      return "CERTIFICATE_EXPIRED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CLIENT_CERTIFICATE_CONTAINS_ERRORS:
      return "CLIENT_CERTIFICATE_CONTAINS_ERRORS";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_REVOKED:
      return "CERTIFICATE_REVOKED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CERTIFICATE_IS_INVALID:
      return "CERTIFICATE_IS_INVALID";
    case COREWEBVIEW2_WEB_ERROR_STATUS_SERVER_UNREACHABLE:
      return "SERVER_UNREACHABLE";
    case COREWEBVIEW2_WEB_ERROR_STATUS_TIMEOUT:
      return "TIMEOUT";
    case COREWEBVIEW2_WEB_ERROR_STATUS_ERROR_HTTP_INVALID_SERVER_RESPONSE:
      return "ERROR_HTTP_INVALID_SERVER_RESPONSE";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CONNECTION_ABORTED:
      return "CONNECTION_ABORTED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CONNECTION_RESET:
      return "CONNECTION_RESET";
    case COREWEBVIEW2_WEB_ERROR_STATUS_DISCONNECTED:
      return "DISCONNECTED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_CANNOT_CONNECT:
      return "CANNOT_CONNECT";
    case COREWEBVIEW2_WEB_ERROR_STATUS_HOST_NAME_NOT_RESOLVED:
      return "HOST_NAME_NOT_RESOLVED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_OPERATION_CANCELED:
      return "OPERATION_CANCELED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_REDIRECT_FAILED:
      return "REDIRECT_FAILED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_UNEXPECTED_ERROR:
      return "UNEXPECTED_ERROR";
    case COREWEBVIEW2_WEB_ERROR_STATUS_VALID_AUTHENTICATION_CREDENTIALS_REQUIRED:
      return "VALID_AUTHENTICATION_CREDENTIALS_REQUIRED";
    case COREWEBVIEW2_WEB_ERROR_STATUS_VALID_PROXY_AUTHENTICATION_REQUIRED:
      return "VALID_PROXY_AUTHENTICATION_REQUIRED";
  }
  return "UNRECOGNISED";
}

std::string fallback_query(const webview_options& options) {
  const std::filesystem::path index =
      options.ui_folder / std::filesystem::path(L"index.html");
  std::error_code ec;
  const bool exists = std::filesystem::is_regular_file(index, ec) && !ec;
  std::string index_state = "missing";
  if (exists) {
    const std::uintmax_t bytes = std::filesystem::file_size(index, ec);
    index_state = ec ? std::string("unreadable")
                     : ("present, " + std::to_string(bytes) + " bytes");
  }
  std::string query = "?ui=";
  query += percent_encode(
      detail::path_to_utf8(options.ui_folder).value_or("<unrepresentable>"));
  query += "&home=";
  query += percent_encode(home_document_url(options.security));
  query += "&log=";
  query += percent_encode(
      detail::path_to_utf8(options.log_file_path).value_or(""));
  query += "&index=";
  query += percent_encode(index_state);
  query += "&src=";
  query += percent_encode(
      detail::path_to_utf8(options.ui_source_folder).value_or(""));
  query += "&verdict=";
  query += percent_encode(options.ui_path_verdict);
  return query;
}

void log_msg(qcore::logging::level severity, std::string message,
             std::vector<qcore::logging::field> fields = {}) {
  qcore::logging::logger::instance().log(severity, std::move(message),
                                         std::string(kLogSource),
                                         std::move(fields));
}

// Builds a void error in the host.webview category.
qcore::result<void> void_error(std::string message, int code) {
  return qcore::result<void>::err(qcore::make_error(
      code, std::move(message), std::string(detail::kWebViewCategory)));
}


// UTF-8 <-> UTF-16 conversions (WebView2 is UTF-16; the public interface
// is UTF-8) go through the shared detail/utf8.hpp helper (Wave 3,
// item 5) — the local copies that used to live here are gone. A
// conversion failure is an error the caller must handle; it is never a
// silent empty string.
std::string cotaskmem_to_utf8(const wil::unique_cotaskmem_string& text) {
  // A null CoTaskMem string (a getter that was never filled) converts
  // to "". An invalid UTF-16 string (lone surrogates — not expected
  // from the OS, but fail-closed) logs a warning and converts to "":
  // the callers log the drop and never forward a mangled string.
  if (text.get() == nullptr) {
    return {};
  }
  const qcore::result<std::string> converted =
      detail::wide_to_utf8(text.get());
  if (!converted.has_value()) {
    log_msg(qcore::logging::level::warning,
            "COM string is not valid UTF-16; dropping it");
    return {};
  }
  return converted.value();
}

// §7 rule 4: permission-kind names for is_permission_allowed(). v1 denies
// ALL permissions; the predicate is the single source of that policy, so
// the adapter maps the COM enum to a name and asks it instead of deciding
// here. Unknown / future kinds map to "unknown" (still denied).
std::string_view permission_kind_name(COREWEBVIEW2_PERMISSION_KIND kind) {
  switch (kind) {
    case COREWEBVIEW2_PERMISSION_KIND_GEOLOCATION:
      return "geolocation";
    case COREWEBVIEW2_PERMISSION_KIND_CAMERA:
      return "camera";
    case COREWEBVIEW2_PERMISSION_KIND_MICROPHONE:
      return "microphone";
    case COREWEBVIEW2_PERMISSION_KIND_NOTIFICATIONS:
      return "notifications";
    case COREWEBVIEW2_PERMISSION_KIND_OTHER_SENSORS:
      return "other_sensors";
    case COREWEBVIEW2_PERMISSION_KIND_CLIPBOARD_READ:
      return "clipboard-read";
    default:
      return "unknown";
  }
}

// §5.5: the raw COM enum never leaks — mapped to process_failure_kind at
// this boundary. Render-process unresponsiveness counts as a renderer
// failure (the recovery machine reloads); sandbox-helper / PPAPI kinds
// have no qcore counterpart and map to unknown (log-only, no reload).
process_failure_kind map_process_failed_kind(
    COREWEBVIEW2_PROCESS_FAILED_KIND kind) {
  switch (kind) {
    case COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_EXITED:
    case COREWEBVIEW2_PROCESS_FAILED_KIND_RENDER_PROCESS_UNRESPONSIVE:
      return process_failure_kind::renderer;
    case COREWEBVIEW2_PROCESS_FAILED_KIND_FRAME_RENDER_PROCESS_EXITED:
      return process_failure_kind::frame;
    case COREWEBVIEW2_PROCESS_FAILED_KIND_BROWSER_PROCESS_EXITED:
      return process_failure_kind::browser;
    case COREWEBVIEW2_PROCESS_FAILED_KIND_UTILITY_PROCESS_EXITED:
      return process_failure_kind::utility;
    case COREWEBVIEW2_PROCESS_FAILED_KIND_GPU_PROCESS_EXITED:
      return process_failure_kind::gpu;
    default:
      return process_failure_kind::unknown;
  }
}

std::string_view process_failed_kind_name(process_failure_kind kind) {
  switch (kind) {
    case process_failure_kind::renderer:
      return "renderer";
    case process_failure_kind::frame:
      return "frame";
    case process_failure_kind::browser:
      return "browser";
    case process_failure_kind::utility:
      return "utility";
    case process_failure_kind::gpu:
      return "gpu";
    case process_failure_kind::unknown:
      return "unknown";
  }
  return "unknown";
}

class webview_adapter : public webview {
 public:
  explicit webview_adapter(webview_options options)
      : options_(std::move(options)) {}

  ~webview_adapter() override { release_resources(); }

  webview_adapter(const webview_adapter&) = delete;
  webview_adapter& operator=(const webview_adapter&) = delete;
  webview_adapter(webview_adapter&&) = delete;
  webview_adapter& operator=(webview_adapter&&) = delete;

  qcore::result<void> create(void* parent_window) override {
    // HOST-03: options first — an empty user-data folder fails
    // closed before any WebView2 call.
    qcore::result<void> options_valid =
        validate_webview_options(options_);
    if (!options_valid.has_value()) {
      return options_valid;
    }
    if (parent_window == nullptr) {
      return void_error("create: parent window is null",
                        qcore::errors::kInvalidArgument);
    }
    if (closed_) {
      return void_error("create: webview is closed",
                        qcore::errors::kInvalidArgument);
    }
    if (started_) {
      return void_error("create: already started",
                        qcore::errors::kInvalidArgument);
    }
    parent_ = static_cast<HWND>(parent_window);

    // Synchronous runtime pre-check (§4.2): if the Runtime is missing this
    // fails here with err(kErrorWebView2RuntimeMissing) — no crash, no
    // exception, no async chain started. The host maps the code to
    // kExitRuntimeMissing (host.hpp). PR C adds the floor: a Runtime
    // older than kMinimumRuntimeVersion fails with
    // kErrorWebView2RuntimeTooOld (same exit code, same remediation),
    // and an unparseable version string is a plain startup failure
    // with the raw string logged — never a guess.
    wil::unique_cotaskmem_string version;
    const HRESULT version_hr =
        ::GetAvailableCoreWebView2BrowserVersionString(nullptr, &version);
    if (FAILED(version_hr)) {
      return void_error("WebView2 Runtime not found on this machine",
                        kErrorWebView2RuntimeMissing);
    }
    const std::string version_text = cotaskmem_to_utf8(version);
    log_msg(qcore::logging::level::info,
            "WebView2 Runtime version " + version_text);
    const std::optional<runtime_version> parsed =
        parse_runtime_version(version_text);
    if (!parsed.has_value()) {
      log_msg(qcore::logging::level::error,
              "WebView2 Runtime version string is unparseable: " +
                  version_text);
      return void_error(
          "WebView2 Runtime version string is unparseable: " + version_text,
          qcore::errors::kInternal);
    }
    if (!runtime_version_at_least(parsed.value(), kMinimumRuntimeVersion)) {
      return void_error(
          "WebView2 Runtime " + version_text +
              " is older than the minimum supported Runtime 94.0.992.31; "
              "install the current WebView2 Runtime",
          kErrorWebView2RuntimeTooOld);
    }

    started_ = true;
    startup_started_at_ = std::chrono::steady_clock::now();
    last_hop_at_ = startup_started_at_;
    record_hop(startup_hop::environment_requested);
    if (options_.stall_environment_for_test) {
      // Test seam: the chain stops here; the host's startup deadline
      // is what ends this start.
      return qcore::result<void>::ok();
    }

    const std::wstring user_data_folder =
        options_.user_data_folder.wstring();
    // NOTE (Wave 3, item 5): .wstring() is the native wide form — no
    // conversion takes place here, so there is nothing lossy to route
    // through detail/utf8.hpp. The lossy direction would be the
    // narrow-string accessor (ANSI on Windows); it is never used for a
    // Win32 boundary.
    // One-shot completion handler; `this` capture is bounded as documented
    // in the file header (host destroys the adapter only after startup
    // settles; closed_ guards the close-before-completion case).
    const auto alive = alive_;
    const HRESULT hr = ::CreateCoreWebView2EnvironmentWithOptions(
        nullptr,
        user_data_folder.c_str(),
        nullptr,  // no environment options: no --remote-debugging-port,
                  // ever (§7 rule 15)
        Microsoft::WRL::Callback<
            ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
            [this, alive](HRESULT error_code,
                          ICoreWebView2Environment* environment) -> HRESULT {
              if (!*alive) {
                // The adapter is gone: do not touch it. The
                // environment reference WebView2 handed us is
                // released by the callback's own interface
                // handling; nothing here may dereference this.
                return S_OK;
              }
              return on_environment_created(error_code, environment);
            })
            .Get());
    if (FAILED(hr)) {
      return qcore::result<void>::err(detail::hresult_to_error(
          hr, "CreateCoreWebView2EnvironmentWithOptions"));
    }
    // create() returns once the chain has started. Readiness arrives via
    // on_ready, failure via on_startup_failed. NEVER block here: the
    // completion handlers run on this STA UI thread, so waiting would
    // deadlock.
    return qcore::result<void>::ok();
  }

  qcore::result<void> navigate_home() override {
    return navigate_to(home_document_url(options_.security));
  }

  qcore::result<void> reload() override {
    if (core_ == nullptr) {
      return void_error("reload: webview is not created yet",
                        qcore::errors::kInternal);
    }
    const HRESULT hr = core_->Reload();
    if (FAILED(hr)) {
      return qcore::result<void>::err(
          detail::hresult_to_error(hr, "Reload"));
    }
    return qcore::result<void>::ok();
  }

  qcore::result<void> post_message(const std::string& json) override {
    if (json.empty()) {
      return void_error("post_message: empty JSON",
                        qcore::errors::kInvalidArgument);
    }
    if (core_ == nullptr) {
      return void_error("post_message: webview is not created yet",
                        qcore::errors::kInternal);
    }
    // Wave 3, item 5: invalid UTF-8 fails the call — the old code
    // posted an empty string to the page in that case.
    const qcore::result<std::wstring> wide =
        detail::utf8_to_wide(json);
    if (!wide.has_value()) {
      return void_error("post_message: message is not valid UTF-8",
                        qcore::errors::kInvalidArgument);
    }
    const HRESULT hr = core_->PostWebMessageAsJson(wide.value().c_str());
    if (FAILED(hr)) {
      return qcore::result<void>::err(
          detail::hresult_to_error(hr, "PostWebMessageAsJson"));
    }
    return qcore::result<void>::ok();
  }

  qcore::result<void> close() override {
    release_resources();
    return qcore::result<void>::ok();
  }

  void set_message_callback(
      std::function<void(std::string)> callback) override {
    message_callback_ = std::move(callback);
  }

  void set_process_failed_callback(
      std::function<void(process_failure_kind)> callback) override {
    process_failed_callback_ = std::move(callback);
  }

  void set_navigation_callback(
      std::function<bool(const std::string&)> callback) override {
    navigation_callback_ = std::move(callback);
  }

  qcore::result<void> resize(webview_bounds bounds) override {
    if (controller_ == nullptr) {
      return void_error("resize: webview is not created yet",
                        qcore::errors::kInternal);
    }
    const LONG left = static_cast<LONG>(bounds.x);
    const LONG top = static_cast<LONG>(bounds.y);
    const RECT rect{left, top, left + static_cast<LONG>(bounds.width),
                    top + static_cast<LONG>(bounds.height)};
    const HRESULT hr = controller_->put_Bounds(rect);
    if (FAILED(hr)) {
      return qcore::result<void>::err(
          detail::hresult_to_error(hr, "put_Bounds"));
    }
    return qcore::result<void>::ok();
  }

  qcore::result<void> set_visible(bool visible) override {
    if (controller_ == nullptr) {
      return void_error("set_visible: webview is not created yet",
                        qcore::errors::kInternal);
    }
    const HRESULT hr =
        controller_->put_IsVisible(visible ? TRUE : FALSE);
    if (FAILED(hr)) {
      return qcore::result<void>::err(
          detail::hresult_to_error(hr, "put_IsVisible"));
    }
    return qcore::result<void>::ok();
  }

  qcore::result<void> focus() override {
    if (controller_ == nullptr) {
      return void_error("focus: webview is not created yet",
                        qcore::errors::kInternal);
    }
    const HRESULT hr = controller_->MoveFocus(
        COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
    if (FAILED(hr)) {
      return qcore::result<void>::err(
          detail::hresult_to_error(hr, "MoveFocus"));
    }
    return qcore::result<void>::ok();
  }

  qcore::result<void> navigate_to(const std::string& url) override {
    // §7 rule 2, via the policy predicate (the host sets the navigation
    // callback to the same predicate for NavigationStarting; this is the
    // programmatic-navigation half of it, e.g. chrome://crash in Debug).
    if (!is_navigation_allowed(options_.security, url)) {
      // HOST-05: error text carries the origin only.
      return void_error("navigation denied: " + url_origin_for_log(url),
                        qcore::errors::kInvalidArgument);
    }
    if (core_ == nullptr) {
      return void_error("navigate_to: webview is not created yet",
                        qcore::errors::kInternal);
    }
    // Wave 3, item 5: invalid UTF-8 fails the call instead of
    // navigating to an empty URL.
    const qcore::result<std::wstring> wide = detail::utf8_to_wide(url);
    if (!wide.has_value()) {
      return void_error("navigate_to: URL is not valid UTF-8",
                        qcore::errors::kInvalidArgument);
    }
    record_hop(startup_hop::navigation_requested);
    const HRESULT hr = core_->Navigate(wide.value().c_str());
    if (SUCCEEDED(hr)) {
      last_navigation_url_ = url;
    }
    if (FAILED(hr)) {
      return qcore::result<void>::err(
          detail::hresult_to_error(hr, "Navigate"));
    }
    return qcore::result<void>::ok();
  }

 private:
  // Maps an async-startup HRESULT to a qcore::error. REGDB_E_CLASSNOTREG
  // (0x80040154) means the Runtime is not registered on this machine and
  // maps to kErrorWebView2RuntimeMissing (host exit code kExitRuntimeMissing,
  // host.hpp); everything else goes through hresult_to_error().
  static qcore::error map_startup_error(HRESULT hr,
                                        std::string_view context) {
    if (hr == REGDB_E_CLASSNOTREG) {
      return qcore::make_error(
          kErrorWebView2RuntimeMissing,
          std::string(context) +
              ": WebView2 Runtime is not registered (REGDB_E_CLASSNOTREG)",
          std::string(detail::kWebViewCategory));
    }
    return detail::hresult_to_error(hr, context);
  }

  // ORDER D: record a startup hop with its timing and log it, so the
  // log carries a timestamped line at every hop instead of silence
  // between "host created" and "navigation completed".
  void record_hop(startup_hop hop) {
    const auto now = std::chrono::steady_clock::now();
    const std::int64_t reached = std::chrono::duration_cast<std::chrono::milliseconds>(
        now - startup_started_at_).count();
    const std::int64_t step = std::chrono::duration_cast<std::chrono::milliseconds>(
        now - last_hop_at_).count();
    last_hop_at_ = now;
    const std::size_t index = static_cast<std::size_t>(hop) - 1;
    if (index < hops_.size()) {
      hops_[index] = startup_hop_timing{hop, reached, step};
    }
    last_hop_ = hop;
    log_msg(qcore::logging::level::info,
            std::string("startup hop: ") + startup_hop_name(hop),
            {{"elapsed_ms", std::to_string(reached)},
             {"step_ms", std::to_string(step)}});
  }

  std::string hop_report() const {
    std::string report = "last hop: ";
    report += startup_hop_name(last_hop_);
    for (const startup_hop_timing& timing : hops_) {
      if (timing.reached_after_ms < 0) {
        continue;
      }
      report += "; ";
      report += startup_hop_name(timing.hop);
      report += " at ";
      report += std::to_string(timing.reached_after_ms);
      report += "ms (step ";
      report += std::to_string(timing.step_ms);
      report += "ms)";
    }
    return report;
  }

 public:
  startup_progress startup_progress_snapshot() const override {
    startup_progress progress;
    progress.hops = hops_;
    progress.last_hop = last_hop_;
    progress.elapsed_ms =
        deadline_reported_elapsed_ms_ >= 0
            ? deadline_reported_elapsed_ms_
            : std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now() - startup_started_at_)
                  .count();
    return progress;
  }

  void fail_startup_deadline() override {
    if (ready_signalled_ || startup_failed_signalled_) {
      return;
    }
    // ORDER F, one clock: the verdict and the elapsed it reports come
    // from this one instant, measured from the same origin the hops
    // use. The host's timer was armed a few milliseconds after that
    // origin, so the raw difference can land a tick under the
    // deadline; a fired deadline never reports less than the
    // deadline it enforced.
    const std::int64_t raw_elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - startup_started_at_)
            .count();
    const std::int64_t deadline_ms = options_.startup_deadline.count();
    deadline_reported_elapsed_ms_ =
        raw_elapsed < deadline_ms ? deadline_ms : raw_elapsed;
    const std::string stalled = last_hop_ == startup_hop::none
        ? "environment requested"
        : startup_hop_name(static_cast<startup_hop>(
              static_cast<std::uint8_t>(last_hop_) + 1));
    fail_startup(qcore::make_error(
        qcore::errors::kInternal,
        "WebView2 startup deadline exceeded: stalled before " + stalled +
            " (elapsed " + std::to_string(deadline_reported_elapsed_ms_) +
            "ms of " + std::to_string(deadline_ms) + "ms deadline; " +
            hop_report() + ")",
        std::string(detail::kWebViewCategory)));
  }

 private:
  // Logs the failure and invokes on_startup_failed at most once. Never
  // fires after on_ready (startup failure precedes readiness by
  // construction, but the guard makes the ordering explicit).
  void fail_startup(const qcore::error& error) {
    log_msg(qcore::logging::level::error,
            "WebView2 startup failed: " + error.to_string());
    if (startup_failed_signalled_ || ready_signalled_) {
      return;
    }
    startup_failed_signalled_ = true;
    if (options_.on_startup_failed != nullptr) {
      try {
        options_.on_startup_failed(error);
      } catch (...) {
        log_msg(qcore::logging::level::error,
                "unexpected exception in on_startup_failed callback");
      }
    }
  }

  // Invokes on_ready exactly once. Called on the first successful
  // NavigationCompleted, and on the fallback path (see
  // on_navigation_completed) so the window is shown and never stays
  // hidden even when the UI cannot load.
  void signal_ready() {
    if (ready_signalled_) {
      return;
    }
    ready_signalled_ = true;
    if (options_.on_ready != nullptr) {
      try {
        options_.on_ready();
      } catch (...) {
        log_msg(qcore::logging::level::error,
                "unexpected exception in on_ready callback");
      }
    }
  }

  HRESULT on_environment_created(HRESULT error_code,
                                 ICoreWebView2Environment* environment) noexcept {
    try {
      if (closed_) {
        return S_OK;
      }
      if (FAILED(error_code)) {
        fail_startup(map_startup_error(error_code,
                                       "CreateCoreWebView2Environment"));
        return S_OK;
      }
      if (environment == nullptr) {
        fail_startup(qcore::make_error(
            qcore::errors::kInternal,
            "CreateCoreWebView2Environment returned a null environment",
            std::string(detail::kWebViewCategory)));
        return S_OK;
      }
      environment_ = environment;
      record_hop(startup_hop::environment_created);
      // One-shot completion handler; `this` capture bounded as documented
      // in the file header.
      const auto alive = alive_;
      record_hop(startup_hop::controller_requested);
      const HRESULT hr = environment_->CreateCoreWebView2Controller(
          parent_,
          Microsoft::WRL::Callback<
              ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
              [this, alive](HRESULT controller_error,
                            ICoreWebView2Controller* controller) -> HRESULT {
                if (!*alive) {
                  // The adapter is gone: release what WebView2
                  // just handed us instead of calling into
                  // freed memory.
                  if (controller != nullptr) {
                    controller->Close();
                  }
                  return S_OK;
                }
                return on_controller_created(controller_error, controller);
              })
              .Get());
      if (FAILED(hr)) {
        fail_startup(
            detail::hresult_to_error(hr, "CreateCoreWebView2Controller"));
      }
      return S_OK;
    } catch (...) {
      detail::log_best_effort_noexcept([] {
        log_msg(qcore::logging::level::error,
                "unexpected exception in environment completion handler");
      });
      return S_OK;
    }
  }

  HRESULT on_controller_created(HRESULT error_code,
                                ICoreWebView2Controller* controller) noexcept {
    try {
      if (closed_) {
        return S_OK;
      }
      if (FAILED(error_code)) {
        fail_startup(map_startup_error(error_code,
                                       "CreateCoreWebView2Controller"));
        return S_OK;
      }
      if (controller == nullptr) {
        fail_startup(qcore::make_error(
            qcore::errors::kInternal,
            "CreateCoreWebView2Controller returned a null controller",
            std::string(detail::kWebViewCategory)));
        return S_OK;
      }
      controller_ = controller;
      record_hop(startup_hop::controller_created);
      // Controller2 carries DefaultBackgroundColor (Zero White Flash).
      auto controller2 =
          detail::query_interface<ICoreWebView2Controller2>(
              controller_.get(), "query ICoreWebView2Controller2");
      if (!controller2.has_value()) {
        fail_startup(controller2.error());
        return S_OK;
      }
      controller2_ = controller2.value();
      wil::com_ptr<ICoreWebView2> core;
      const HRESULT core_hr = controller_->get_CoreWebView2(&core);
      if (FAILED(core_hr)) {
        fail_startup(
            detail::hresult_to_error(core_hr, "get_CoreWebView2"));
        return S_OK;
      }
      core_ = core;
      const qcore::result<void> applied =
          apply_settings_and_register_handlers();
      if (!applied.has_value()) {
        fail_startup(applied.error());
        return S_OK;
      }
      const qcore::result<void> navigated = navigate_home();
      if (!navigated.has_value()) {
        fail_startup(navigated.error());
        return S_OK;
      }
      return S_OK;
    } catch (...) {
      detail::log_best_effort_noexcept([] {
        log_msg(qcore::logging::level::error,
                "unexpected exception in controller completion handler");
      });
      return S_OK;
    }
  }

  // Applies the §7 settings, the virtual-host mapping, and registers ALL
  // event handlers — all BEFORE the first navigation (navigate_home() runs
  // after this returns). A failure here fails startup via fail_startup();
  // any handlers already registered are removed by close() (their tokens
  // are stored below) or by the destructor.
  qcore::result<void> apply_settings_and_register_handlers() {
    // Converts one COM call's HRESULT into a result; every call below is
    // checked through it — no unchecked COM calls in this file.
    const auto checked = [](HRESULT call_result, std::string_view context) {
      if (FAILED(call_result)) {
        return qcore::result<void>::err(
            detail::hresult_to_error(call_result, context));
      }
      return qcore::result<void>::ok();
    };

    // §7 rule 5/Zero White Flash: dark background BEFORE the first
    // navigation, so no white flash appears while the page loads.
    if (const qcore::result<void> step = checked(
            controller2_->put_DefaultBackgroundColor(kDarkBackground),
            "put_DefaultBackgroundColor");
        !step.has_value()) {
      return step;
    }

    // Controller bounds = parent client rect.
    RECT bounds{};
    if (::GetClientRect(parent_, &bounds) == FALSE) {
      return void_error("GetClientRect failed",
                        qcore::errors::kInternal);
    }
    if (const qcore::result<void> step =
            checked(controller_->put_Bounds(bounds), "put_Bounds");
        !step.has_value()) {
      return step;
    }

    wil::com_ptr<ICoreWebView2Settings> settings;
    const HRESULT settings_hr = core_->get_Settings(&settings);
    if (FAILED(settings_hr)) {
      return qcore::result<void>::err(
          detail::hresult_to_error(settings_hr, "get_Settings"));
    }
    // The pinned values are decided ONCE, as pure data
    // (webview_settings_policy, security.hpp — unit-tested there);
    // this block only applies them, one checked() per field. Keep it
    // flat and greppable: the PR body carries the grep evidence that
    // every policy field has exactly one put_* below.
    const webview_settings_policy pinned =
        webview_settings_for(options_.security);
    // put_AreBrowserAcceleratorKeysEnabled lives on
    // ICoreWebView2Settings3, not the base settings interface (SDK
    // 1.0.4370.26) — calling it on `settings` is C2039 (run #29).
    // Settings4 (autofill), Settings5 (pinch zoom) and Settings6
    // (swipe navigation) follow the same pattern. Every QI is fatal:
    // a Runtime too old to expose a pinned interface fails startup
    // here (fail-closed), and the pre-check in create() rejects such
    // a Runtime earlier with kErrorWebView2RuntimeTooOld.
    auto settings3 = detail::query_interface<ICoreWebView2Settings3>(
        settings.get(), "query ICoreWebView2Settings3");
    if (!settings3.has_value()) {
      return qcore::result<void>::err(settings3.error());
    }
    auto settings4 = detail::query_interface<ICoreWebView2Settings4>(
        settings.get(), "query ICoreWebView2Settings4");
    if (!settings4.has_value()) {
      return qcore::result<void>::err(settings4.error());
    }
    auto settings5 = detail::query_interface<ICoreWebView2Settings5>(
        settings.get(), "query ICoreWebView2Settings5");
    if (!settings5.has_value()) {
      return qcore::result<void>::err(settings5.error());
    }
    auto settings6 = detail::query_interface<ICoreWebView2Settings6>(
        settings.get(), "query ICoreWebView2Settings6");
    if (!settings6.has_value()) {
      return qcore::result<void>::err(settings6.error());
    }
    // §7 rule 5: no context menus. §7 rule 6: no script dialogs.
    // §7 rule 8: DevTools + browser accelerator keys in Debug only.
    // §7 rule 9: no zoom control (and no pinch zoom). §7 rule 10: no
    // status bar. §7 rule 11: script enabled (the local UI needs JS,
    // local origin only). §7 rule 16: NO host objects —
    // AddHostObjectToScript is never used anywhere; the bridge is
    // messages only. PR C pins (security.hpp): no built-in error
    // page (failures go through the host fallback + recovery FSM),
    // web messages explicitly on (origins gated by §7 rule 12), no
    // general autofill, no password autosave, no swipe navigation.
    if (const qcore::result<void> step = checked(
            settings->put_AreDefaultContextMenusEnabled(
                pinned.are_default_context_menus_enabled ? TRUE : FALSE),
            "put_AreDefaultContextMenusEnabled");
        !step.has_value()) {
      return step;
    }
    if (const qcore::result<void> step = checked(
            settings->put_AreDefaultScriptDialogsEnabled(
                pinned.are_default_script_dialogs_enabled ? TRUE : FALSE),
            "put_AreDefaultScriptDialogsEnabled");
        !step.has_value()) {
      return step;
    }
    if (const qcore::result<void> step = checked(
            settings->put_AreDevToolsEnabled(
                pinned.are_dev_tools_enabled ? TRUE : FALSE),
            "put_AreDevToolsEnabled");
        !step.has_value()) {
      return step;
    }
    if (const qcore::result<void> step = checked(
            settings3.value()->put_AreBrowserAcceleratorKeysEnabled(
                pinned.are_browser_accelerator_keys_enabled ? TRUE : FALSE),
            "put_AreBrowserAcceleratorKeysEnabled");
        !step.has_value()) {
      return step;
    }
    if (const qcore::result<void> step = checked(
            settings->put_IsZoomControlEnabled(
                pinned.is_zoom_control_enabled ? TRUE : FALSE),
            "put_IsZoomControlEnabled");
        !step.has_value()) {
      return step;
    }
    if (const qcore::result<void> step = checked(
            settings->put_IsStatusBarEnabled(
                pinned.is_status_bar_enabled ? TRUE : FALSE),
            "put_IsStatusBarEnabled");
        !step.has_value()) {
      return step;
    }
    if (const qcore::result<void> step = checked(
            settings->put_IsScriptEnabled(pinned.is_script_enabled ? TRUE
                                                                      : FALSE),
            "put_IsScriptEnabled");
        !step.has_value()) {
      return step;
    }
    if (const qcore::result<void> step = checked(
            settings->put_AreHostObjectsAllowed(
                pinned.are_host_objects_allowed ? TRUE : FALSE),
            "put_AreHostObjectsAllowed");
        !step.has_value()) {
      return step;
    }
    if (const qcore::result<void> step = checked(
            settings->put_IsBuiltInErrorPageEnabled(
                pinned.is_built_in_error_page_enabled ? TRUE : FALSE),
            "put_IsBuiltInErrorPageEnabled");
        !step.has_value()) {
      return step;
    }
    if (const qcore::result<void> step = checked(
            settings->put_IsWebMessageEnabled(
                pinned.is_web_message_enabled ? TRUE : FALSE),
            "put_IsWebMessageEnabled");
        !step.has_value()) {
      return step;
    }
    if (const qcore::result<void> step = checked(
            settings4.value()->put_IsGeneralAutofillEnabled(
                pinned.is_general_autofill_enabled ? TRUE : FALSE),
            "put_IsGeneralAutofillEnabled");
        !step.has_value()) {
      return step;
    }
    if (const qcore::result<void> step = checked(
            settings4.value()->put_IsPasswordAutosaveEnabled(
                pinned.is_password_autosave_enabled ? TRUE : FALSE),
            "put_IsPasswordAutosaveEnabled");
        !step.has_value()) {
      return step;
    }
    if (const qcore::result<void> step = checked(
            settings5.value()->put_IsPinchZoomEnabled(
                pinned.is_pinch_zoom_enabled ? TRUE : FALSE),
            "put_IsPinchZoomEnabled");
        !step.has_value()) {
      return step;
    }
    if (const qcore::result<void> step = checked(
            settings6.value()->put_IsSwipeNavigationEnabled(
                pinned.is_swipe_navigation_enabled ? TRUE : FALSE),
            "put_IsSwipeNavigationEnabled");
        !step.has_value()) {
      return step;
    }

    // §7 rule 1: the UI is served ONLY through the virtual host, with CORS
    // denied. Host name and folder come from the policy/options, and the
    // folder is the exe-relative ui/ folder (never the working directory).
    // Wave 3, item 5: the host name is UTF-8 in the policy and UTF-16 in
    // the API — an invalid-UTF-8 host name fails startup instead of
    // mapping an empty host. The folder uses .wstring() (native wide,
    // no conversion — see the note at the user-data folder above).
    const qcore::result<std::wstring> host_name_result =
        detail::utf8_to_wide(options_.security.allowed_host);
    if (!host_name_result.has_value()) {
      return void_error("allowed_host is not valid UTF-8",
                        qcore::errors::kInvalidArgument);
    }
    // The UI host is answered by the resource-requested handler, not by a
    // folder mapping. A mapping takes the request before the handler sees it,
    // which made the /results/ route unreachable: the page's fetch was
    // answered as a missing file (ERR_FILE_NOT_FOUND) instead of by the host.
    // One handler answers every URL under this origin, so the frozen
    // same-origin contract holds and no second mechanism can disagree.
    ui_root_ = options_.ui_folder;
    ui_origin_ = "https://" + options_.security.allowed_host;
    auto core3 = detail::query_interface<ICoreWebView2_3>(
        core_.get(), "query ICoreWebView2_3");
    if (!core3.has_value()) {
      return qcore::result<void>::err(core3.error());
    }

    // ORDER 66 Stage C: the asset hosts. Same mapping call, different access
    // kind: the page fetches faces from another virtual host, which is a
    // cross-origin request, so these are mapped ALLOW while the UI host stays
    // DENY_CORS. Navigation is still limited to allowed_host by the policy,
    // so an asset host can be read from but never navigated to.
    for (const auto& asset : options_.asset_hosts) {
      const qcore::result<std::wstring> asset_host_name =
          detail::utf8_to_wide(asset.host);
      if (!asset_host_name.has_value()) {
        return void_error("asset host is not valid UTF-8",
                          qcore::errors::kInvalidArgument);
      }
      if (const qcore::result<void> step = checked(
              core3.value()->SetVirtualHostNameToFolderMapping(
                  asset_host_name.value().c_str(),
                  asset.folder.wstring().c_str(),
                  COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW),
              "SetVirtualHostNameToFolderMapping (asset host)");
          !step.has_value()) {
        return step;
      }
    }

    // Event handlers. Each Callback captures `this`, bounded as documented
    // in the file header (removed in close() before Close()/release).
    if (const qcore::result<void> step = checked(
            core_->add_NavigationStarting(
                Microsoft::WRL::Callback<
                    ICoreWebView2NavigationStartingEventHandler>(
                    [this](ICoreWebView2* /*sender*/,
                           ICoreWebView2NavigationStartingEventArgs* args)
                        -> HRESULT {
                      return on_navigation_starting(args);
                    })
                    .Get(),
                &navigation_starting_token_),
            "add_NavigationStarting");
        !step.has_value()) {
      return step;
    }
    // HOST-02: frame (iframe) navigations get the same policy as
    // top-level navigations — FrameNavigationStarting is hooked to
    // the same decision path, so a frame cannot navigate anywhere
    // the top-level page could not.
    if (const qcore::result<void> step = checked(
            core_->add_FrameNavigationStarting(
                Microsoft::WRL::Callback<
                    ICoreWebView2NavigationStartingEventHandler>(
                    [this](ICoreWebView2* /*sender*/,
                           ICoreWebView2NavigationStartingEventArgs* args)
                        -> HRESULT {
                      return on_frame_navigation_starting(args);
                    })
                    .Get(),
                &frame_navigation_starting_token_),
            "add_FrameNavigationStarting");
        !step.has_value()) {
      return step;
    }
    if (const qcore::result<void> step = checked(
            core_->add_NewWindowRequested(
                Microsoft::WRL::Callback<
                    ICoreWebView2NewWindowRequestedEventHandler>(
                    [this](ICoreWebView2* /*sender*/,
                           ICoreWebView2NewWindowRequestedEventArgs* args)
                        -> HRESULT {
                      return on_new_window_requested(args);
                    })
                    .Get(),
                &new_window_token_),
            "add_NewWindowRequested");
        !step.has_value()) {
      return step;
    }
    if (const qcore::result<void> step = checked(
            core_->add_PermissionRequested(
                Microsoft::WRL::Callback<
                    ICoreWebView2PermissionRequestedEventHandler>(
                    [this](ICoreWebView2* /*sender*/,
                           ICoreWebView2PermissionRequestedEventArgs* args)
                        -> HRESULT {
                      return on_permission_requested(args);
                    })
                    .Get(),
                &permission_token_),
            "add_PermissionRequested");
        !step.has_value()) {
      return step;
    }
    // add_ContextMenuRequested lives on ICoreWebView2_11, not the base
    // interface (SDK 1.0.4370.26) — calling it on `core_` is C2039
    // (run #29). Stored as a member: release_resources() removes the
    // handler through the same interface.
    auto core11_result = detail::query_interface<ICoreWebView2_11>(
        core_.get(), "query ICoreWebView2_11");
    if (!core11_result.has_value()) {
      return qcore::result<void>::err(core11_result.error());
    }
    core11_ = core11_result.value();
    if (const qcore::result<void> step = checked(
            core11_->add_ContextMenuRequested(
                Microsoft::WRL::Callback<
                    ICoreWebView2ContextMenuRequestedEventHandler>(
                    [this](ICoreWebView2* /*sender*/,
                           ICoreWebView2ContextMenuRequestedEventArgs* args)
                        -> HRESULT {
                      return on_context_menu_requested(args);
                    })
                    .Get(),
                &context_menu_token_),
            "add_ContextMenuRequested");
        !step.has_value()) {
      return step;
    }
    if (const qcore::result<void> step = checked(
            core_->add_ScriptDialogOpening(
                Microsoft::WRL::Callback<
                    ICoreWebView2ScriptDialogOpeningEventHandler>(
                    [this](ICoreWebView2* /*sender*/,
                           ICoreWebView2ScriptDialogOpeningEventArgs* args)
                        -> HRESULT {
                      return on_script_dialog_opening(args);
                    })
                    .Get(),
                &script_dialog_token_),
            "add_ScriptDialogOpening");
        !step.has_value()) {
      return step;
    }
    // add_DownloadStarting lives on ICoreWebView2_4, not the base
    // interface (SDK 1.0.4370.26) — calling it on `core_` is C2039
    // (run #29). Stored as a member: release_resources() removes the
    // handler through the same interface.
    auto core4_result = detail::query_interface<ICoreWebView2_4>(
        core_.get(), "query ICoreWebView2_4");
    if (!core4_result.has_value()) {
      return qcore::result<void>::err(core4_result.error());
    }
    core4_ = core4_result.value();
    if (const qcore::result<void> step = checked(
            core4_->add_DownloadStarting(
                Microsoft::WRL::Callback<
                    ICoreWebView2DownloadStartingEventHandler>(
                    [this](ICoreWebView2* /*sender*/,
                           ICoreWebView2DownloadStartingEventArgs* args)
                        -> HRESULT {
                      return on_download_starting(args);
                    })
                    .Get(),
                &download_token_),
            "add_DownloadStarting");
        !step.has_value()) {
      return step;
    }
    if (const qcore::result<void> step = checked(
            core_->add_WebMessageReceived(
                Microsoft::WRL::Callback<
                    ICoreWebView2WebMessageReceivedEventHandler>(
                    [this](ICoreWebView2* /*sender*/,
                           ICoreWebView2WebMessageReceivedEventArgs* args)
                        -> HRESULT {
                      return on_web_message_received(args);
                    })
                    .Get(),
                &web_message_token_),
            "add_WebMessageReceived");
        !step.has_value()) {
      return step;
    }
    if (const qcore::result<void> step = checked(
            core_->add_ProcessFailed(
                Microsoft::WRL::Callback<
                    ICoreWebView2ProcessFailedEventHandler>(
                    [this](ICoreWebView2* /*sender*/,
                           ICoreWebView2ProcessFailedEventArgs* args)
                        -> HRESULT {
                      return on_process_failed(args);
                    })
                    .Get(),
                &process_failed_token_),
            "add_ProcessFailed");
        !step.has_value()) {
      return step;
    }
    if (const qcore::result<void> step = checked(
            core_->add_NavigationCompleted(
                Microsoft::WRL::Callback<
                    ICoreWebView2NavigationCompletedEventHandler>(
                    [this](ICoreWebView2* /*sender*/,
                           ICoreWebView2NavigationCompletedEventArgs* args)
                        -> HRESULT {
                      return on_navigation_completed(args);
                    })
                    .Get(),
                &navigation_completed_token_),
            "add_NavigationCompleted");
        !step.has_value()) {
      return step;
    }
    if (options_.lookup_frame_result) {
      result_origin_ = "https://" + options_.security.allowed_host;
      // Filter the whole UI origin, not only the results prefix: the route
      // itself stays narrow (the handler checks the prefix), while a request
      // that reaches the handler at all can never be missed because a
      // narrower filter failed to match.
      const auto filter = detail::utf8_to_wide(result_origin_ + "/*");
      if (!filter.has_value()) {
        return qcore::result<void>::err(filter.error());
      }
      // ICoreWebView2_22 registers the same filter with explicit request
      // source kinds; the base call covers the document's own requests only,
      // and the page's fetch of a result is exactly the request that must not
      // be missed. Fall back to the base interface when it is absent.
      auto core22_result = detail::query_interface<ICoreWebView2_22>(
          core_.get(), "query ICoreWebView2_22");
      if (core22_result.has_value()) {
        if (const auto step = checked(
                core22_result.value()->AddWebResourceRequestedFilterWithRequestSourceKinds(
                    filter.value().c_str(),
                    COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL,
                    COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS_ALL),
                "AddWebResourceRequestedFilterWithRequestSourceKinds");
            !step.has_value()) {
          return step;
        }
      } else if (const auto step = checked(core_->AddWebResourceRequestedFilter(
                     filter.value().c_str(), COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL),
                     "AddWebResourceRequestedFilter"); !step.has_value()) {
        return step;
      }
      log_msg(qcore::logging::level::info,
              "frame result route armed for " + result_origin_ + "/results/");
      if (const auto step = checked(core_->add_WebResourceRequested(
              Microsoft::WRL::Callback<ICoreWebView2WebResourceRequestedEventHandler>(
                  [this](ICoreWebView2*, ICoreWebView2WebResourceRequestedEventArgs* args) {
                    return on_frame_resource(args);
                  }).Get(), &resource_requested_token_),
              "add_WebResourceRequested"); !step.has_value()) {
        return step;
      }
    }
    return qcore::result<void>::ok();
  }

  // Answers one request for the UI itself, out of the folder the app shipped.
  // The path is normalised and refused by default (detail::ui_asset), and the
  // file is opened through the same no-reparse helper the rest of the host
  // uses, so a junction cannot redirect it.
  HRESULT serve_ui_asset(const std::string& url, std::string_view method,
                         ICoreWebView2WebResourceRequestedEventArgs* args) noexcept {
    try {
      constexpr std::uint64_t kMaxAssetBytes = 8ULL * 1024ULL * 1024ULL;
      const auto respond = [this, args](const std::vector<std::uint8_t>* body,
                                        int status, const wchar_t* reason,
                                        const std::wstring& headers) -> HRESULT {
        wil::com_ptr<IStream> stream;
        if (const HRESULT hr = ::CreateStreamOnHGlobal(nullptr, TRUE, &stream); FAILED(hr)) {
          return hr;
        }
        if (body != nullptr && !body->empty()) {
          ULONG written = 0;
          const auto count = static_cast<ULONG>(body->size());
          if (const HRESULT hr = stream->Write(body->data(), count, &written);
              FAILED(hr) || written != count) {
            return FAILED(hr) ? hr : STG_E_WRITEFAULT;
          }
          if (const HRESULT hr = stream->Seek(LARGE_INTEGER{}, STREAM_SEEK_SET, nullptr);
              FAILED(hr)) {
            return hr;
          }
        }
        wil::com_ptr<ICoreWebView2WebResourceResponse> response;
        const HRESULT hr = environment_->CreateWebResourceResponse(
            stream.get(), status, reason, headers.c_str(), &response);
        if (FAILED(hr)) {
          return hr;
        }
        return args->put_Response(response.get());
      };
      static const std::wstring kNotFoundHeaders = L"Cache-Control: no-store";
      const auto not_found = [&respond]() -> HRESULT {
        return respond(nullptr, 404, L"Not Found", kNotFoundHeaders);
      };
      if (method != "GET") {
        return not_found();
      }
      const auto relative = detail::normalize_ui_asset_path(
          std::string_view(url).substr(ui_origin_.size()));
      if (!relative.has_value()) {
        log_msg(qcore::logging::level::warning, "ui asset refused: " + url);
        return not_found();
      }
      const auto wide = detail::utf8_to_path(relative.value());
      if (!wide.has_value()) {
        return not_found();
      }
      auto opened = qcore::security::open_file_no_reparse(ui_root_ / wide.value());
      if (!opened.has_value()) {
        log_msg(qcore::logging::level::warning,
                "ui asset missing: " + relative.value());
        return not_found();
      }
      LARGE_INTEGER size{};
      if (::GetFileSizeEx(opened.value().native_handle(), &size) == FALSE ||
          size.QuadPart <= 0 ||
          static_cast<std::uint64_t>(size.QuadPart) > kMaxAssetBytes) {
        return not_found();
      }
      std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size.QuadPart));
      DWORD read = 0;
      if (::ReadFile(opened.value().native_handle(), bytes.data(),
                     static_cast<DWORD>(bytes.size()), &read, nullptr) == FALSE ||
          read != static_cast<DWORD>(bytes.size())) {
        return not_found();
      }
      const auto mime = detail::ui_asset_mime_type(relative.value());
      const auto wide_mime = detail::utf8_to_wide(mime);
      if (!wide_mime.has_value()) {
        return not_found();
      }
      std::wstring headers = L"Content-Type: " + wide_mime.value() +
                             L"\r\nCache-Control: no-store"
                             L"\r\nX-Content-Type-Options: nosniff";
      if (detail::ui_asset_is_opaque(relative.value())) {
        headers += L"\r\nContent-Disposition: attachment";
      }
      return respond(&bytes, 200, L"OK", headers);
    } catch (...) {
      return E_FAIL;
    }
  }

  HRESULT on_frame_resource(ICoreWebView2WebResourceRequestedEventArgs* args) noexcept {
    try {
      if (closed_ || args == nullptr) {
        return S_OK;
      }
      // Entry line on purpose: a request that never arrives and a request
      // rejected before the route are the same silence from the page. This
      // is a diagnostic for a preview-enabled host and drops to debug once
      // the route is proven in the staged package.
      log_msg(qcore::logging::level::info, "frame resource event");
      wil::com_ptr<ICoreWebView2WebResourceRequest> request;
      const HRESULT request_hr = args->get_Request(&request);
      if (FAILED(request_hr) || !request) {
        return FAILED(request_hr) ? request_hr : E_UNEXPECTED;
      }
      wil::unique_cotaskmem_string uri;
      wil::unique_cotaskmem_string method;
      const HRESULT uri_hr = request->get_Uri(&uri);
      if (FAILED(uri_hr)) {
        return uri_hr;
      }
      const HRESULT method_hr = request->get_Method(&method);
      if (FAILED(method_hr)) {
        return method_hr;
      }
      const std::string url = cotaskmem_to_utf8(uri);
      const std::string prefix = result_origin_ + "/results/";
      if (!url.starts_with(prefix)) {
        if (url.starts_with(ui_origin_)) {
          return serve_ui_asset(url, cotaskmem_to_utf8(method), args);
        }
        // A results request that arrives under another spelling is the one
        // case that must not pass silently.
        if (url.find("/results/") != std::string::npos) {
          log_msg(qcore::logging::level::warning,
                  "frame route saw a results URL outside " + prefix + ": " + url);
        }
        return S_OK;
      }
      const auto bytes = cotaskmem_to_utf8(method) == "GET"
          ? options_.lookup_frame_result(std::string_view(url).substr(result_origin_.size()))
          : nullptr;
      // The route is the only way the page can reach a result, so a request
      // that arrives and a lookup that misses are both worth a line: a
      // missing interception and a wrong id look identical from the page.
      log_msg(qcore::logging::level::info,
              "frame result request " + url +
                  (bytes ? " served " + std::to_string(bytes->size()) + " bytes"
                         : " not found"));
      wil::com_ptr<IStream> stream;
      if (const HRESULT hr = ::CreateStreamOnHGlobal(nullptr, TRUE, &stream); FAILED(hr)) {
        return hr;
      }
      if (bytes) {
        if (bytes->size() > std::numeric_limits<ULONG>::max()) {
          return E_INVALIDARG;
        }
        ULONG written = 0;
        const auto count = static_cast<ULONG>(bytes->size());
        if (const HRESULT hr = stream->Write(bytes->data(), count, &written);
            FAILED(hr) || written != count) {
          return FAILED(hr) ? hr : STG_E_WRITEFAULT;
        }
        if (const HRESULT hr = stream->Seek(LARGE_INTEGER{}, STREAM_SEEK_SET, nullptr);
            FAILED(hr)) {
          return hr;
        }
      }
      wil::com_ptr<ICoreWebView2WebResourceResponse> response;
      const HRESULT hr = environment_->CreateWebResourceResponse(stream.get(),
          bytes ? 200 : 404, bytes ? L"OK" : L"Not Found",
          bytes ? L"Content-Type: image/png\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff"
                : L"Cache-Control: no-store", &response);
      if (FAILED(hr)) {
        return hr;
      }
      return args->put_Response(response.get());
    } catch (...) {
      return E_FAIL;
    }
  }

  // §7 rule 2: NavigationStarting — the host's callback is
  // is_navigation_allowed; a denied navigation is cancelled. Fail closed:
  // an unreadable URI, a missing callback, or a throwing callback all
  // deny. (The predicate already allows chrome://crash only in
  // non-NDEBUG builds.)
  HRESULT on_navigation_starting(
      ICoreWebView2NavigationStartingEventArgs* args) noexcept {
    try {
      if (closed_ || args == nullptr) {
        return S_OK;
      }
      wil::unique_cotaskmem_string uri;
      const HRESULT uri_hr = args->get_Uri(&uri);
      if (FAILED(uri_hr)) {
        log_msg(qcore::logging::level::error,
                "NavigationStarting: could not read the URI; cancelling");
        const HRESULT cancel_hr = args->put_Cancel(TRUE);
        if (FAILED(cancel_hr)) {
          log_msg(qcore::logging::level::error,
                  "NavigationStarting: put_Cancel failed: " +
                      detail::hresult_to_error(cancel_hr, "put_Cancel")
                          .to_string());
        }
        return S_OK;
      }
      const std::string url = cotaskmem_to_utf8(uri);
      log_msg(qcore::logging::level::info, "navigation starting: " + url);
      if (!navigation_allowed(url)) {
        const HRESULT cancel_hr = args->put_Cancel(TRUE);
        if (FAILED(cancel_hr)) {
          log_msg(qcore::logging::level::error,
                  "NavigationStarting: put_Cancel failed: " +
                      detail::hresult_to_error(cancel_hr, "put_Cancel")
                          .to_string());
        }
        // HOST-05: log the origin only — never path/query/fragment.
        log_msg(qcore::logging::level::warning,
                "navigation cancelled: " + url_origin_for_log(url));
      } else if (options_.on_top_level_navigation) {
        options_.on_top_level_navigation();
      }
      return S_OK;
    } catch (...) {
      detail::log_best_effort_noexcept([] {
        log_msg(qcore::logging::level::error,
                "unexpected exception in NavigationStarting handler");
      });
      return S_OK;
    }
  }

  // Shared navigation decision for top-level and frame
  // navigations (HOST-02): the host's callback decides; a missing
  // or throwing callback denies (fail closed).
  bool navigation_allowed(const std::string& url) noexcept {
    if (navigation_callback_ == nullptr) {
      return false;
    }
    try {
      return navigation_callback_(url);
    } catch (...) {
      detail::log_best_effort_noexcept([] {
        log_msg(qcore::logging::level::error,
                "navigation callback threw; denying navigation");
      });
      return false;
    }
  }

  // HOST-02: FrameNavigationStarting — identical policy and
  // fail-closed behavior to NavigationStarting above.
  HRESULT on_frame_navigation_starting(
      ICoreWebView2NavigationStartingEventArgs* args) noexcept {
    try {
      if (closed_ || args == nullptr) {
        return S_OK;
      }
      wil::unique_cotaskmem_string uri;
      const HRESULT uri_hr = args->get_Uri(&uri);
      if (FAILED(uri_hr)) {
        log_msg(qcore::logging::level::error,
                "FrameNavigationStarting: could not read the URI; "
                "cancelling");
        const HRESULT cancel_hr = args->put_Cancel(TRUE);
        if (FAILED(cancel_hr)) {
          log_msg(qcore::logging::level::error,
                  "FrameNavigationStarting: put_Cancel failed: " +
                      detail::hresult_to_error(cancel_hr, "put_Cancel")
                          .to_string());
        }
        return S_OK;
      }
      const std::string url = cotaskmem_to_utf8(uri);
      log_msg(qcore::logging::level::info, "frame navigation starting: " + url);
      if (!navigation_allowed(url)) {
        const HRESULT cancel_hr = args->put_Cancel(TRUE);
        if (FAILED(cancel_hr)) {
          log_msg(qcore::logging::level::error,
                  "FrameNavigationStarting: put_Cancel failed: " +
                      detail::hresult_to_error(cancel_hr, "put_Cancel")
                          .to_string());
        }
        log_msg(qcore::logging::level::warning,
                "frame navigation cancelled: " + url_origin_for_log(url));
      }
      return S_OK;
    } catch (...) {
      detail::log_best_effort_noexcept([] {
        log_msg(qcore::logging::level::error,
                "unexpected exception in FrameNavigationStarting handler");
      });
      return S_OK;
    }
  }

  // §7 rule 3: popups — always handled (cancelled), no new windows.
  HRESULT on_new_window_requested(
      ICoreWebView2NewWindowRequestedEventArgs* args) noexcept {
    try {
      if (closed_ || args == nullptr) {
        return S_OK;
      }
      const HRESULT handled_hr = args->put_Handled(TRUE);
      if (FAILED(handled_hr)) {
        log_msg(qcore::logging::level::error,
                "NewWindowRequested: put_Handled failed: " +
                    detail::hresult_to_error(handled_hr, "put_Handled")
                        .to_string());
      }
      log_msg(qcore::logging::level::debug,
              "new window request denied");
      return S_OK;
    } catch (...) {
      detail::log_best_effort_noexcept([] {
        log_msg(qcore::logging::level::error,
                "unexpected exception in NewWindowRequested handler");
      });
      return S_OK;
    }
  }

  // §7 rule 4: permissions — deny all, via is_permission_allowed() (the
  // single source of the policy; always false in v1).
  HRESULT on_permission_requested(
      ICoreWebView2PermissionRequestedEventArgs* args) noexcept {
    try {
      if (closed_ || args == nullptr) {
        return S_OK;
      }
      COREWEBVIEW2_PERMISSION_KIND kind{};
      const HRESULT kind_hr = args->get_PermissionKind(&kind);
      if (FAILED(kind_hr)) {
        kind = static_cast<COREWEBVIEW2_PERMISSION_KIND>(0);
      }
      const std::string_view kind_name = permission_kind_name(kind);
      const bool allowed = is_permission_allowed(
          options_.security, std::string(kind_name));
      const HRESULT state_hr =
          args->put_State(allowed ? COREWEBVIEW2_PERMISSION_STATE_ALLOW
                                  : COREWEBVIEW2_PERMISSION_STATE_DENY);
      if (FAILED(state_hr)) {
        log_msg(qcore::logging::level::error,
                "PermissionRequested: put_State failed: " +
                    detail::hresult_to_error(state_hr, "put_State")
                        .to_string());
      }
      if (!allowed) {
        log_msg(qcore::logging::level::debug,
                "permission denied: " + std::string(kind_name));
      }
      return S_OK;
    } catch (...) {
      detail::log_best_effort_noexcept([] {
        log_msg(qcore::logging::level::error,
                "unexpected exception in PermissionRequested handler");
      });
      return S_OK;
    }
  }

  // §7 rule 5: context menu suppressed (also disabled in settings).
  HRESULT on_context_menu_requested(
      ICoreWebView2ContextMenuRequestedEventArgs* args) noexcept {
    try {
      if (closed_ || args == nullptr) {
        return S_OK;
      }
      const HRESULT handled_hr = args->put_Handled(TRUE);
      if (FAILED(handled_hr)) {
        log_msg(qcore::logging::level::error,
                "ContextMenuRequested: put_Handled failed: " +
                    detail::hresult_to_error(handled_hr, "put_Handled")
                        .to_string());
      }
      return S_OK;
    } catch (...) {
      detail::log_best_effort_noexcept([] {
        log_msg(qcore::logging::level::error,
                "unexpected exception in ContextMenuRequested handler");
      });
      return S_OK;
    }
  }

  // §7 rule 6: script dialogs denied. NOTE — the SDK exposes NO Handled
  // flag on these args (verified against the WebView2 Win32 reference:
  // members are Accept / get_Uri / get_Kind / get_Message /
  // get_ResultText / put_ResultText / get_DefaultText / GetDeferral). The
  // documented way to deny is to return WITHOUT calling Accept(): that
  // answers Cancel/false/null to confirm/prompt, dismisses alert, and no
  // default dialog ever appears because AreDefaultScriptDialogsEnabled is
  // FALSE (this event only fires in that case). The dialog message itself
  // is never logged (page content).
  HRESULT on_script_dialog_opening(
      ICoreWebView2ScriptDialogOpeningEventArgs* args) noexcept {
    try {
      if (closed_ || args == nullptr) {
        return S_OK;
      }
      log_msg(qcore::logging::level::debug,
              "script dialog denied (not shown, not accepted)");
      return S_OK;
    } catch (...) {
      detail::log_best_effort_noexcept([] {
        log_msg(qcore::logging::level::error,
                "unexpected exception in ScriptDialogOpening handler");
      });
      return S_OK;
    }
  }

  // §7 rule 7: downloads — always cancelled.
  HRESULT on_download_starting(
      ICoreWebView2DownloadStartingEventArgs* args) noexcept {
    try {
      if (closed_ || args == nullptr) {
        return S_OK;
      }
      const HRESULT cancel_hr = args->put_Cancel(TRUE);
      if (FAILED(cancel_hr)) {
        log_msg(qcore::logging::level::error,
                "DownloadStarting: put_Cancel failed: " +
                    detail::hresult_to_error(cancel_hr, "put_Cancel")
                        .to_string());
      }
      log_msg(qcore::logging::level::debug, "download cancelled");
      return S_OK;
    } catch (...) {
      detail::log_best_effort_noexcept([] {
        log_msg(qcore::logging::level::error,
                "unexpected exception in DownloadStarting handler");
      });
      return S_OK;
    }
  }

  // §7 rule 12: WebMessageReceived — origin is checked FIRST, before any
  // parsing. A bad origin is dropped (warning log, no response, no
  // parsing). A good origin is handed to the message callback as raw JSON
  // (the host feeds it to bridge.handle_incoming and posts the response
  // back). Messages are data only — never eval, never script injection.
  // The log carries the size only, never payload contents.
  HRESULT on_web_message_received(
      ICoreWebView2WebMessageReceivedEventArgs* args) noexcept {
    try {
      if (closed_ || args == nullptr) {
        return S_OK;
      }
      wil::unique_cotaskmem_string source;
      const HRESULT source_hr = args->get_Source(&source);
      if (FAILED(source_hr)) {
        log_msg(qcore::logging::level::error,
                "WebMessageReceived: could not read the source; dropping");
        return S_OK;
      }
      const std::string origin = cotaskmem_to_utf8(source);
      if (!is_message_origin_allowed(options_.security, origin)) {
        // HOST-05: log the origin only (Source can carry a path).
        log_msg(qcore::logging::level::warning,
                "dropped WebMessage from disallowed origin: " +
                    url_origin_for_log(origin));
        return S_OK;
      }
      wil::unique_cotaskmem_string json;
      const HRESULT json_hr = args->get_WebMessageAsJson(&json);
      if (FAILED(json_hr)) {
        log_msg(qcore::logging::level::error,
                "WebMessageReceived: could not read the message; dropping");
        return S_OK;
      }
      const std::string raw = cotaskmem_to_utf8(json);
      if (message_callback_ == nullptr) {
        log_msg(qcore::logging::level::warning,
                "WebMessage received with no message callback set; dropping");
        return S_OK;
      }
      log_msg(qcore::logging::level::debug, "WebMessage received",
              {{"size", std::to_string(raw.size())}});
      try {
        message_callback_(raw);
      } catch (...) {
        log_msg(qcore::logging::level::error,
                "unexpected exception in message callback");
      }
      return S_OK;
    } catch (...) {
      detail::log_best_effort_noexcept([] {
        log_msg(qcore::logging::level::error,
                "unexpected exception in WebMessageReceived handler");
      });
      return S_OK;
    }
  }

  // §6.4: ProcessFailed — the raw COM kind is mapped to
  // process_failure_kind at this boundary and handed to the host's
  // recovery machine; this adapter takes no recovery action itself.
  HRESULT on_process_failed(
      ICoreWebView2ProcessFailedEventArgs* args) noexcept {
    try {
      if (closed_ || args == nullptr) {
        return S_OK;
      }
      // Value-initialised kind would be 0 (BROWSER_PROCESS_EXITED), so a
      // failed getter must NOT fall through to the map — it is unknown.
      COREWEBVIEW2_PROCESS_FAILED_KIND kind{};
      const HRESULT kind_hr = args->get_ProcessFailedKind(&kind);
      const process_failure_kind mapped =
          SUCCEEDED(kind_hr) ? map_process_failed_kind(kind)
                             : process_failure_kind::unknown;
      log_msg(qcore::logging::level::warning,
              "WebView2 process failed: " +
                  std::string(process_failed_kind_name(mapped)));
      if (process_failed_callback_ != nullptr) {
        try {
          process_failed_callback_(mapped);
        } catch (...) {
          log_msg(qcore::logging::level::error,
                  "unexpected exception in process-failed callback");
        }
      }
      return S_OK;
    } catch (...) {
      detail::log_best_effort_noexcept([] {
        log_msg(qcore::logging::level::error,
                "unexpected exception in ProcessFailed handler");
      });
      return S_OK;
    }
  }

  // First successful completion signals on_ready (exactly once). A failed
  // completion BEFORE readiness takes the fallback branch: if
  // ui/fallback.html exists, navigate to it once (its own successful
  // completion then signals on_ready); if it does NOT exist yet — the
  // Step 3 state, ui/ lands in Step 4 — log and signal on_ready anyway so
  // the window is shown and never stays hidden. After readiness, a failed
  // completion is only logged: recovery from later failures belongs to the
  // host's recovery machine (reload vs. fallback), not to this adapter.
  HRESULT on_navigation_completed(
      ICoreWebView2NavigationCompletedEventArgs* args) noexcept {
    try {
      if (closed_ || args == nullptr) {
        return S_OK;
      }
      BOOL success = FALSE;
      const HRESULT success_hr = args->get_IsSuccess(&success);
      if (FAILED(success_hr)) {
        log_msg(qcore::logging::level::error,
                "NavigationCompleted: could not read IsSuccess");
        success = FALSE;
      }
      // The browser's own error code (SDK 1.0.4370.26 exposes it on this
      // interface; it was added in 0.9.430). This is the value that separates
      // a host the browser could not resolve from one it reached and refused,
      // and it is logged for EVERY navigation, not only the failures: a
      // success carrying a code is worth seeing too, and a failure with
      // UNKNOWN is a different problem from one with CANNOT_CONNECT.
      COREWEBVIEW2_WEB_ERROR_STATUS web_status =
          COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
      const HRESULT web_status_hr = args->get_WebErrorStatus(&web_status);
      const std::string web_status_text =
          FAILED(web_status_hr)
              ? std::string("unavailable")
              : std::to_string(static_cast<int>(web_status));
      const std::string web_status_name =
          FAILED(web_status_hr) ? std::string("unavailable")
                                : web_error_status_name(web_status);
      log_msg(success == TRUE ? qcore::logging::level::info
                              : qcore::logging::level::warning,
              "navigation completed",
              {{"success", success == TRUE ? "true" : "false"},
               {"web_error_status", web_status_text},
               {"web_error_status_name", web_status_name},
               {"url", last_navigation_url_},
               {"phase", ready_signalled_ ? "after_startup" : "first"}});
      if (success == TRUE) {
        if (!ready_signalled_) {
          record_hop(startup_hop::navigation_completed);
        }
        signal_ready();
        return S_OK;
      }
      if (ready_signalled_) {
        log_msg(qcore::logging::level::warning,
                "navigation failed after startup");
        return S_OK;
      }
      // A failed first navigation is the one failure whose only other
      // symptom is a blank window, so record what the host actually knows:
      // the URL it asked for, the ui folder it resolved, where that folder
      // was staged from, and the app's verdict on the source path. The
      // The pinned SDK (1.0.4370.26) has had get_WebErrorStatus since
      // 0.9.430, so the browser's own code is recorded above; these facts
      // separate a path problem from a WebView2 problem, and they are
      // printed on the fallback page.
      const std::string diagnostics = fallback_query(options_);
      const std::string ui_folder_text =
          detail::path_to_utf8(options_.ui_folder)
              .value_or("<unrepresentable path>");
      const std::string ui_source_text =
          detail::path_to_utf8(options_.ui_source_folder).value_or("");
      const std::string log_file_text =
          detail::path_to_utf8(options_.log_file_path).value_or("");
      log_msg(qcore::logging::level::warning,
              "initial navigation failed",
              {{"url", home_document_url(options_.security)},
               {"ui_folder", ui_folder_text},
               {"ui_source", ui_source_text},
               {"path_verdict", options_.ui_path_verdict},
               {"web_error_status", web_status_text},
               {"web_error_status_name", web_status_name},
               {"log_file", log_file_text}});
      // The app's own report, before the fallback is attempted: a native
      // dialog cannot be blocked by the folder that just failed, which is
      // what makes it the right surface for this failure. Exactly once, and
      // a callback that throws must not take the navigation handler with it.
      if (!ui_failure_reported_) {
        ui_failure_reported_ = true;
        if (options_.on_ui_load_failed) {
          try {
            ui_load_failure failure;
            failure.reason = "navigation_failed";
            failure.home_url = home_document_url(options_.security);
            failure.ui_folder = ui_folder_text;
            failure.ui_source = ui_source_text;
            failure.path_verdict = options_.ui_path_verdict;
            failure.web_error_status = web_status_text;
            failure.web_error_status_name = web_status_name;
            failure.log_file = log_file_text;
            options_.on_ui_load_failed(failure);
          } catch (...) {
            detail::log_best_effort_noexcept([] {
              log_msg(qcore::logging::level::error,
                      "the app's UI-failure reporter threw");
            });
          }
        }
      }
      if (!fallback_attempted_) {
        fallback_attempted_ = true;
        const std::filesystem::path fallback =
            options_.ui_folder / std::filesystem::path(kFallbackFileName);
        std::error_code ec;
        if (std::filesystem::exists(fallback, ec) && !ec) {
          const std::string fallback_url =
              home_url(options_.security) + "fallback.html" + diagnostics;
          log_msg(qcore::logging::level::warning,
                  "initial navigation failed; loading the fallback page",
                  {{"url", fallback_url}});
          const qcore::result<void> navigated = navigate_to(fallback_url);
          if (!navigated.has_value()) {
            log_msg(qcore::logging::level::error,
                    "fallback navigation failed: " +
                        navigated.error().to_string());
            signal_ready();
          }
          return S_OK;
        }
      }
      log_msg(qcore::logging::level::warning,
              "no fallback page next to index.html; showing the window "
              "anyway so the failure is not invisible");
      signal_ready();
      return S_OK;
    } catch (...) {
      detail::log_best_effort_noexcept([] {
        log_msg(qcore::logging::level::error,
                "unexpected exception in NavigationCompleted handler");
      });
      return S_OK;
    }
  }

  // Idempotent teardown: safe to call from close() and from the
  // destructor, and safe when close() was already called. Removes every
  // registered handler (tokens still at their default value 0 were never
  // registered and are skipped), then controller Close(), then releases
  // all com_ptrs. Never throws (destructor safety).
  void release_resources() noexcept {
    try {
      if (closed_) {
        return;
      }
      // Set first: any callback that fires during teardown sees closed_
      // and returns immediately.
      closed_ = true;
      // From here on, no pending one-shot completion may touch
      // this object: the shared flag outlives the adapter, so
      // a completion delivered after destruction sees false
      // and releases what WebView2 handed it instead of
      // calling into freed memory (run #178 asan).
      *alive_ = false;
      if (core_ != nullptr) {
        if (resource_requested_token_.value != 0) {
          core_->remove_WebResourceRequested(resource_requested_token_);
        }
        if (navigation_starting_token_.value != 0) {
          core_->remove_NavigationStarting(navigation_starting_token_);
        }
        if (frame_navigation_starting_token_.value != 0) {
          core_->remove_FrameNavigationStarting(
              frame_navigation_starting_token_);
        }
        if (new_window_token_.value != 0) {
          core_->remove_NewWindowRequested(new_window_token_);
        }
        if (permission_token_.value != 0) {
          core_->remove_PermissionRequested(permission_token_);
        }
        if (context_menu_token_.value != 0 && core11_ != nullptr) {
          core11_->remove_ContextMenuRequested(context_menu_token_);
        }
        if (script_dialog_token_.value != 0) {
          core_->remove_ScriptDialogOpening(script_dialog_token_);
        }
        if (download_token_.value != 0 && core4_ != nullptr) {
          core4_->remove_DownloadStarting(download_token_);
        }
        if (web_message_token_.value != 0) {
          core_->remove_WebMessageReceived(web_message_token_);
        }
        if (process_failed_token_.value != 0) {
          core_->remove_ProcessFailed(process_failed_token_);
        }
        if (navigation_completed_token_.value != 0) {
          core_->remove_NavigationCompleted(navigation_completed_token_);
        }
      }
      if (controller_ != nullptr) {
        const HRESULT hr = controller_->Close();
        if (FAILED(hr)) {
          log_msg(qcore::logging::level::warning,
                  "controller Close failed: " +
                      detail::hresult_to_error(hr, "Close").to_string());
        }
      }
      controller2_.reset();
      controller_.reset();
      core4_.reset();
      core11_.reset();
      core_.reset();
      environment_.reset();
      parent_ = nullptr;
    } catch (...) {
      // close() / the destructor must never throw: the failure is only
      // visible in the debugger (run #30: bugprone-empty-catch).
      OutputDebugStringA(
          "qcore-host: unexpected exception in release_resources\n");
    }
  }

  webview_options options_;
  HWND parent_ = nullptr;
  wil::com_ptr<ICoreWebView2Environment> environment_;
  wil::com_ptr<ICoreWebView2Controller> controller_;
  wil::com_ptr<ICoreWebView2Controller2> controller2_;
  wil::com_ptr<ICoreWebView2> core_;
  // Derived core interfaces, queried once at registration time (run #29)
  // and reused for removal in release_resources(): ICoreWebView2_4
  // (DownloadStarting) and ICoreWebView2_11 (ContextMenuRequested).
  wil::com_ptr<ICoreWebView2_4> core4_;
  wil::com_ptr<ICoreWebView2_11> core11_;

  std::function<void(std::string)> message_callback_;
  std::function<void(process_failure_kind)> process_failed_callback_;
  std::function<bool(const std::string&)> navigation_callback_;

  std::string result_origin_;
  std::string ui_origin_;
  std::filesystem::path ui_root_;
  EventRegistrationToken resource_requested_token_{};
  EventRegistrationToken navigation_starting_token_{};
  EventRegistrationToken frame_navigation_starting_token_{};
  EventRegistrationToken new_window_token_{};
  EventRegistrationToken permission_token_{};
  EventRegistrationToken context_menu_token_{};
  EventRegistrationToken script_dialog_token_{};
  EventRegistrationToken download_token_{};
  EventRegistrationToken web_message_token_{};
  EventRegistrationToken process_failed_token_{};
  EventRegistrationToken navigation_completed_token_{};

  bool started_ = false;
  bool closed_ = false;
  // WebView2's CreateCoreWebView2Environment /
  // CreateCoreWebView2Controller completions are one-shot,
  // untokenised and uncancellable, and they capture this.
  // The flag below is shared with those callbacks so a
  // completion that fires after this object is gone can see
  // that before it touches anything. WebView2 delivers them
  // on the thread that created the environment, which is
  // the host thread, so a plain bool is sufficient.
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  bool ready_signalled_ = false;
  std::chrono::steady_clock::time_point startup_started_at_{};
  std::chrono::steady_clock::time_point last_hop_at_{};
  std::array<startup_hop_timing, 6> hops_{};
  startup_hop last_hop_ = startup_hop::none;
  // ORDER F: set when the deadline fires; the snapshot then reports
  // this elapsed, so verdict and report share one clock.
  std::int64_t deadline_reported_elapsed_ms_ = -1;
  bool startup_failed_signalled_ = false;
  bool fallback_attempted_ = false;
  // The URL the last Navigate call asked for, so every navigation result is
  // logged beside the exact string that produced it.
  std::string last_navigation_url_;
  // The app's UI-failure reporter runs at most once per process, so a
  // navigation that fails repeatedly cannot stack dialogs on the user.
  bool ui_failure_reported_ = false;
};

}  // namespace


// Resolves the ui/ folder from the executable path (GetModuleFileNameW),
// never from the current working directory (amendment 3). A 32 KiB buffer
// covers long paths; a return value equal to the buffer size would mean
// truncation and is treated as a failure.
// Wave 3, item 5: the executable path stays wide end to end
// (GetModuleFileNameW -> std::filesystem::path from the wstring) — no
// UTF-8 is involved at this boundary, so there is no conversion to route
// through detail/utf8.hpp, and no narrow-string accessor (ANSI) call
// to lose a non-ASCII directory name on the way.
qcore::result<std::filesystem::path> resolve_ui_folder() {
  std::wstring buffer(32768, L'\0');
  const DWORD length = ::GetModuleFileNameW(
      nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
  if (length == 0 || length >= buffer.size()) {
    return qcore::result<std::filesystem::path>::err(qcore::make_error(
        qcore::errors::kInternal,
        "GetModuleFileNameW failed while resolving the ui folder",
        std::string(detail::kWebViewCategory)));
  }
  buffer.resize(length);
  const std::filesystem::path exe_path{buffer};
  const std::filesystem::path exe_dir = exe_path.parent_path();
  if (exe_dir.empty()) {
    return qcore::result<std::filesystem::path>::err(qcore::make_error(
        qcore::errors::kInternal,
        "executable path has no parent directory",
        std::string(detail::kWebViewCategory)));
  }
  return qcore::result<std::filesystem::path>::ok(exe_dir / "ui");
}

qcore::result<std::unique_ptr<webview>> make_webview(const webview_options& options) {
  // The unique_ptr moves out of the result via take_value() (Phase 03
  // hardening, Wave 1) — the old raw-pointer shape is gone.
  // std::nothrow: allocation failure is reported as an error, never thrown.
  std::unique_ptr<webview> adapter(new (std::nothrow) webview_adapter(options));
  if (adapter == nullptr) {
    return qcore::result<std::unique_ptr<webview>>::err(qcore::make_error(
        qcore::errors::kInternal, "adapter allocation failed",
        std::string(detail::kWebViewCategory)));
  }
  return qcore::result<std::unique_ptr<webview>>::ok(std::move(adapter));
}

}  // namespace qcore::host
