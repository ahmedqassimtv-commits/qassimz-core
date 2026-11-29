// qcore::host::webview — the WebView2 adapter interface (Phase 3, Step 2).
//
// Pure C++: the real implementation (src/webview.cpp + src/detail/) is the
// ONLY file that touches WebView2/COM, and it lands in Step 3. This step
// declares the interface so the headless tests can use a fake_webview.
// `process_failure_kind` is the typed enum from recovery.hpp — the raw COM
// enum never leaks into public headers (the plan's §5.5 sketch wrote
// `int /*kind*/`; the typed enum is the Step 2 decision).
#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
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
// host.hpp documents it and does not redefine it.
inline constexpr int kErrorWebView2RuntimeMissing = 1001;

struct webview_options {
  security_policy security;
  std::filesystem::path ui_folder;         // local UI assets (verified at startup)
  std::filesystem::path user_data_folder;  // isolated WebView2 profile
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
