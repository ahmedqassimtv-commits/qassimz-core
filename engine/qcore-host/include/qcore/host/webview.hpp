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

struct webview_options {
  security_policy security;
  std::filesystem::path ui_folder;         // local UI assets (verified at startup)
  std::filesystem::path user_data_folder;  // isolated WebView2 profile
};

// Resolves the ui/ folder from the executable path (GetModuleFileNameW),
// never from the current working directory (amendment 3). The host refuses
// to start if ui/index.html is missing or unreadable at that location.
// Implemented in Step 3 (needs Win32); declared here so Step 2 code and
// tests can reference the contract.
qcore::result<std::filesystem::path> resolve_ui_folder();

class webview {
 public:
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
};

// Builds the real WebView2 adapter. Implemented in Step 3.
qcore::result<std::unique_ptr<webview>> make_webview(
    const webview_options& options);

}  // namespace qcore::host
