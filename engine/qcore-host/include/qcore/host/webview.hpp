// qcore::host::webview — the WebView2 adapter interface (Phase 3, Step 2).
//
// Pure C++: the real implementation (src/webview.cpp + src/detail/) is the
// ONLY file that touches WebView2/COM, and it lands in Step 3. This step
// declares the interface so the headless tests can use a fake_webview.
// `process_failure_kind` is the typed enum from recovery.hpp — the raw COM
// enum never leaks into public headers (the plan's §5.5 sketch wrote
// `int /*kind*/`; the typed enum is the Step 2 decision).
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <string_view>

#include "qcore/error.hpp"
#include "qcore/host/recovery.hpp"
#include "qcore/host/security.hpp"
#include "qcore/result.hpp"

namespace qcore::host {

// Pinned WebView2 SDK version (vcpkg port `webview2` at baseline ba33ef1a;
// §4.1 of the plan). Reported by host.get_version.
inline constexpr std::string_view kWebView2SdkVersion = "1.0.4370.26";

// create() returns make_error(kErrorWebView2RuntimeMissing, ...,
// "host.webview") when the WebView2 Runtime is missing on the machine; the
// host maps this code to process exit code kExitRuntimeMissing (host.hpp,
// §5.8 / §4.2 of the plan) — never a crash, never a silent failure.
// Distinct from the qcore::errors:: codes (which top out at 5) so the host
// can tell it apart. This is the ONE canonical definition of that value:
// host.hpp documents it and does not redefine it. 9001 sits in the host's
// own block 9000-9099 (docs/ENGINE_API.md section 2); it used to be 1001,
// which the IPC codes had already claimed.
inline constexpr int kErrorWebView2RuntimeMissing = 9001;

// create() returns make_error(kErrorWebView2RuntimeTooOld, ...,
// "host.webview") when a WebView2 Runtime IS installed but is older
// than kMinimumRuntimeVersion (security.hpp) — the oldest Runtime
// that exposes every settings interface the host pins (PR C). The
// host maps it to kExitRuntimeMissing exactly like a missing
// Runtime: the remediation is identical (install the current
// Runtime), and the §9.2 operational test covers both.
inline constexpr int kErrorWebView2RuntimeTooOld = 9002;

// Settings disposition (PR C, V0_2_1 item 3). The pinned values live
// in webview_settings_policy (security.hpp) and are applied by
// webview.cpp; this header records the settings that are
// DELIBERATELY left at their WebView2 defaults, so a future audit
// does not mistake "not set" for "not considered":
//   * UserAgent (ICoreWebView2Settings2): the Edge default. Changing
//     it is a compatibility/fingerprinting decision, not a security
//     toggle, and the UI is local-only.
//   * HiddenPdfToolbarItems (ICoreWebView2Settings7): nothing hidden.
//     There is no PDF surface (downloads are cancelled, §7 rule 7).
//   * IsNonClientRegionSupportEnabled (ICoreWebView2Settings8):
//     false by default; it is an opt-in `app-region` CSS feature the
//     UI does not use.
//   * IsReputationCheckingRequired (ICoreWebView2Settings9): TRUE by
//     default and kept — SmartScreen reputation checking is
//     protective, and only mapped-host navigations occur anyway.
//
// Blank-page residual case (accepted, PR C decision 5): with
// IsBuiltInErrorPageEnabled pinned FALSE, a navigation failure shows
// a blank page instead of Edge's error page. The covered paths:
// on_navigation_completed reports the first failure to
// webview_options::on_ui_load_failed and then navigates to
// ui/fallback.html once, and renderer/process failures go through the
// recovery FSM to the same fallback. The dialog is what covers the case
// the fallback page cannot: a folder the browser process cannot read at
// all, where the fallback page fails to load for the same reason. The
// residual case
// is a mid-session pure navigation failure with no process failure,
// reachable only if the local UI files vanish mid-session
// (navigation is mapped-host-only). It is accepted and documented
// here; no extra wiring is added for it.

// HOST-03: option validation, checked before any WebView2 call.
// An empty user_data_folder is kInvalidArgument (fail closed —
// no silent fallback to the shared default Edge profile).
qcore::result<void> validate_webview_options(
    const struct webview_options& options);

// ORDER 66 Stage C: an extra virtual host the page may FETCH assets from,
// mapped to a local folder. The UI host above serves the page itself; these
// serve what the page pulls in, such as the font faces under
// <store>/served. They are fetch-only by construction: the navigation
// policy still admits navigation to allowed_host alone, so the page can read
// a face from an asset host but can never navigate to one.
struct host_folder_mapping {
  std::string host;                  // e.g. "fonts.qassimz.local"
  std::filesystem::path folder;      // absolute; must exist at create()
};

// The facts a failed UI load hands to the app, so the app can report them on
// a surface that does not depend on the web content that just failed. A page
// served by the same virtual host and the same folder cannot explain that
// folder failing to load: that is precisely the failure it was meant to
// explain. So the first failure goes to a native dialog through
// webview_options::on_ui_load_failed, and the HTML fallback is left to
// failures that happen once the first page is up.
struct ui_load_failure {
  std::string reason;        // stable token: "navigation_failed"
  std::string home_url;      // the URL the first navigation asked for
  std::string ui_folder;     // the folder the virtual host serves, UTF-8
  std::string ui_source;     // where those assets were staged from, UTF-8
  std::string path_verdict;  // the app's classification of ui_source
  // The browser's own error code for the failed navigation, as a decimal
  // string, and the SDK's name for it (e.g. "16" and
  // "HOST_NAME_NOT_RESOLVED"). "unavailable" when the event args refused the
  // read. This is the value that separates a host the browser could not
  // resolve from one it reached and refused.
  std::string web_error_status;
  std::string web_error_status_name;
  std::string log_file;      // the app's log file, UTF-8 (empty when none)
};

// ORDER D: the startup hops, in order. A stalled start names the last
// hop it reached, so a timeout reports a cause instead of a bare expiry.
enum class startup_hop : std::uint8_t {
  none = 0,
  environment_requested,
  environment_created,
  // The request hops for the two steps whose call can block: the call being
  // issued is a different fact from its callback arriving, and without both
  // lines a run that stalls inside CreateCoreWebView2Controller cannot be told
  // apart from one whose callback never came back.
  controller_requested,
  controller_created,
  navigation_requested,
  navigation_completed,
};

inline const char* startup_hop_name(startup_hop hop) noexcept {
  switch (hop) {
    case startup_hop::environment_requested:
      return "environment requested";
    case startup_hop::environment_created:
      return "environment created";
    case startup_hop::controller_requested:
      return "controller requested";
    case startup_hop::controller_created:
      return "controller created";
    case startup_hop::navigation_requested:
      return "navigation requested";
    case startup_hop::navigation_completed:
      return "navigation completed";
    case startup_hop::none:
      return "none";
  }
  return "none";
}

// One hop's timing: when it was reached, and how long the step that
// produced it took. Milliseconds from create() entering the chain.
struct startup_hop_timing {
  startup_hop hop = startup_hop::none;
  std::int64_t reached_after_ms = -1;
  std::int64_t step_ms = -1;
};

struct startup_progress {
  std::array<startup_hop_timing, 6> hops{};
  startup_hop last_hop = startup_hop::none;
  std::int64_t elapsed_ms = 0;
};

// The ONE startup deadline. Both the host options and the adapter options
// default to it, so there is a single number to change and no pair to keep in
// agreement.
//
// It exists to catch a hang, not to bound a cold start. Measured cold
// controller creation on the CI runners spans roughly 4 s to 26.4 s
// (run 48863195940: step_ms=25946, elapsed_ms=26448; run 48897236076:
// step_ms=19588, elapsed_ms=22219), so a 20 s bound refused to start on a
// machine that was merely slow. 120 s is 4.5x the worst measured start: a
// machine twice as slow as our slowest runner still opens, and a genuine hang
// (no hop progress at all) is still caught. A deadline trip no longer ends the
// process either - the host degrades and stays usable.
inline constexpr std::chrono::milliseconds kDefaultStartupDeadline{120000};

struct webview_options {
  security_policy security;
  std::filesystem::path ui_folder;         // local UI assets (verified at startup)
  // Absolute path of the app's own log file, when it keeps one. It is shown
  // on the fallback page (section 6.4) so a start that fails tells the user
  // where the trace is instead of only showing a blank window. Empty when
  // the app keeps no file log; the fallback page then prints a dash.
  std::filesystem::path log_file_path;
  // Where `ui_folder` was staged from, when the app copies its assets out of
  // a folder it does not control (FontDraft does: the archive can be unpacked
  // anywhere, including a OneDrive folder with a non-ASCII name). Reported
  // beside the folder actually served, so a report carries both paths. Empty
  // when the UI is served from where it ships.
  std::filesystem::path ui_source_folder;
  // The app's own classification of ui_source_folder (FontDraft: "ascii-local",
  // "non-ascii: <component>", "reparse: <component>", "unc", "missing").
  // Carried verbatim into the log line, the fallback page and the dialog; the
  // host does not interpret it.
  std::string ui_path_verdict;
  // Invoked ONCE when the first UI load fails, on the thread that delivers
  // WebView2 callbacks (the UI thread), BEFORE the fallback page is attempted.
  // The app shows a native dialog from here: a message box comes from the
  // process, not from web content, so it cannot be blocked by the thing that
  // broke. Empty when the app has nothing to show.
  std::function<void(const ui_load_failure&)> on_ui_load_failed;
  // ORDER 66 Stage C. Empty by default, so every existing app is unchanged.
  // Mapped with COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW: a font fetch
  // from the UI origin to another virtual host is a cross-origin request,
  // and DENY_CORS (the UI host's kind) would refuse it.
  std::vector<host_folder_mapping> asset_hosts;
  // Optional same-origin results route. Called on the UI thread only, with
  // the exact URL path after the origin. A null result serves an empty 404.
  std::function<std::shared_ptr<const std::vector<std::uint8_t>>(std::string_view)>
      lookup_frame_result;
  // Invalidate results when the top-level document starts navigating.
  std::function<void()> on_top_level_navigation;
  // Isolated WebView2 profile. HOST-03 (Breaking Change): an
  // empty user_data_folder now FAILS create() with
  // kInvalidArgument instead of falling back to the shared
  // default Edge profile with a warning.
  std::filesystem::path user_data_folder;
  // Invoked ONCE when the first content is ready — the first
  // NavigationCompleted success — or on the fallback path (see webview.cpp:
  // if the first navigation fails and no fallback page exists yet, on_ready
  // is still invoked so the window is shown and never stays hidden). The
  // host shows the window from this callback (Zero White Flash, §5.1).
  std::function<void()> on_ready;
  // Invoked if the async startup chain fails (environment or controller
  // creation). The error carries the HRESULT context; a missing Runtime
  // arrives here as kErrorWebView2RuntimeMissing.
  std::function<void(qcore::error)> on_startup_failed;
  // ORDER D: bound on the whole startup chain (environment -> controller
  // -> first navigation). The host arms a timer for this long; on expiry
  // the adapter fails startup naming the stalled hop, routed through
  // on_startup_failed like every other startup failure. Zero disables
  // the deadline (startup then waits unbounded, as before).
  std::chrono::milliseconds startup_deadline{kDefaultStartupDeadline};
  // Test seam: record the environment-requested hop and then never ask
  // WebView2 for the environment, so a test can drive a stalled start
  // into the deadline deterministically.
  bool stall_environment_for_test = false;
};

// Resolves the ui/ folder from the executable path (GetModuleFileNameW),
// never from the current working directory (amendment 3). The host refuses
// to start if ui/index.html is missing or unreadable at that location.
// Implemented in Step 3 (needs Win32); declared here so Step 2 code and
// tests can reference the contract.
qcore::result<std::filesystem::path> resolve_ui_folder();

// Controller bounds as one value: the four ints of resize() cannot be
// swapped at a call site (run #30: bugprone-easily-swappable-parameters).
struct webview_bounds {
  int x;
  int y;
  int width;
  int height;
};

class webview {
 public:
  // Non-copyable, non-movable (Phase 02 style): the adapter is owned
  // through unique_ptr<webview>; only the destructor is defaulted.
  webview(const webview&) = delete;
  webview& operator=(const webview&) = delete;
  webview(webview&&) = delete;
  webview& operator=(webview&&) = delete;

  virtual ~webview() = default;
  virtual qcore::result<void> create(void* parent_window) = 0;
  // ORDER D: where startup has got to, and the deadline's verdict. The
  // host arms the timer; on expiry it calls fail_startup_deadline(),
  // which fails startup naming the stalled hop (a no-op once ready or
  // already failed).
  virtual startup_progress startup_progress_snapshot() const = 0;
  virtual void fail_startup_deadline() = 0;
  virtual qcore::result<void> navigate_home() = 0;  // the mapped UI only
  virtual qcore::result<void> reload() = 0;         // recovery path
  virtual qcore::result<void> post_message(const std::string& json) = 0;
  virtual qcore::result<void> close() = 0;          // Close() + release
  virtual void set_message_callback(
      std::function<void(std::string)> callback) = 0;
  virtual void set_process_failed_callback(
      std::function<void(process_failure_kind)> callback) = 0;
  virtual void set_navigation_callback(
      std::function<bool(const std::string&)> callback) = 0;
  // Controller geometry / visibility / focus (window.cpp drives these on
  // WM_SIZE / WM_SHOWWINDOW / WM_SETFOCUS). resize() maps to
  // ICoreWebView2Controller::put_Bounds, set_visible() to put_IsVisible,
  // focus() to MoveFocus(COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC).
  virtual qcore::result<void> resize(webview_bounds bounds) = 0;
  virtual qcore::result<void> set_visible(bool visible) = 0;
  virtual qcore::result<void> focus() = 0;
  // Navigates to `url` ONLY if is_navigation_allowed(policy, url) passes;
  // otherwise returns err() (kInvalidArgument, "navigation denied"). The
  // host uses it for chrome://crash (Debug-only handler, §6.3).
  virtual qcore::result<void> navigate_to(const std::string& url) = 0;

 protected:
  // Only derived adapters construct (the interface itself is abstract).
  // Declared explicitly: declaring the copy constructor above suppresses
  // the implicit default constructor, which derived classes need.
  webview() = default;
};

// Builds the real WebView2 adapter. Implemented in Step 3.
// Returns result<std::unique_ptr<webview>> — the caller owns the adapter
// outright (the host stores it in webview_ directly). The unique_ptr moves
// out of the result via qcore::result<T>::take_value() (Phase 03
// hardening, Wave 1) — the old raw-pointer shape is gone.
qcore::result<std::unique_ptr<webview>> make_webview(
    const webview_options& options);

}  // namespace qcore::host
