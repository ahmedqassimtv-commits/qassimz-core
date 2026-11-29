// qcore::host::host — the application host facade (Phase 3, Step 2).
//
// Declaration only in this step: the wiring (diagnostics install -> window
// -> webview -> loop) lands in Step 3 (host.cpp). The host is a CLASS, not
// globals (amendment 4): one instance owns the window, the WebView2 adapter,
// the bridge, and the lifecycle/recovery machines. No global state.
//
// Exit codes (§5.8, fixed): 0 clean shutdown · 1 startup failure ·
// 2 lifecycle/teardown failure · 3 WebView2 Runtime missing ·
// 4 browser-process failure.
//
// main() stays thin: install the crash handler -> host::create(options) ->
// on success host.run() -> return its exit code.
#pragma once

#include <cstdint>
#include <memory>

#include "qcore/error.hpp"
#include "qcore/host/bridge.hpp"
#include "qcore/host/lifecycle.hpp"
#include "qcore/host/recovery.hpp"
#include "qcore/host/webview.hpp"
#include "qcore/host/window.hpp"
#include "qcore/result.hpp"

namespace qcore::host {

struct host_options {
  window_options window;
  webview_options webview;
  std::uint64_t memory_warning_bytes = 512ULL * 1024 * 1024;  // 512 MiB
  std::uint32_t max_renderer_failures = 3;
  std::uint32_t renderer_failure_window_seconds = 60;
};

class host {
 public:
  static qcore::result<host> create(const host_options& options);

  host(const host&) = delete;
  host& operator=(const host&) = delete;
  host(host&&) noexcept;
  host& operator=(host&&) noexcept;
  ~host();

  // Runs the whole application (message loop). Returns the process exit code.
  int run();
  // Starts the safe-shutdown sequence (called by the bridge on host.shutdown).
  qcore::result<void> request_shutdown();

 private:
  host() = default;

  host_options options_;
  lifecycle lifecycle_;
  recovery recovery_;
  bridge bridge_;
  std::unique_ptr<window> window_;
  std::unique_ptr<webview> webview_;
};

}  // namespace qcore::host
