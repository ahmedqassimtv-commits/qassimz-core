// qcore::host::window — Win32 window wrapper (Phase 3, Step 2).
//
// Declaration only in this step: the implementation (window.cpp —
// RegisterClassEx, WndProc, WM_SIZE, WM_DPICHANGED, WM_CLOSE, fullscreen)
// lands in Step 3. No Windows types appear here: the native handle is an
// opaque void* on purpose.
//
// Fullscreen: WS_OVERLAPPEDWINDOW -> WS_POPUP, placed over the monitor rect;
// previous placement saved and restored on exit from fullscreen. DPI: the
// application manifest declares Per-Monitor V2; WM_DPICHANGED repositions
// the window and rescales the WebView bounds. WM_CLOSE does NOT destroy the
// window directly: it calls the close-requested callback, which starts the
// safe-shutdown sequence (§6.4). Zero White Flash (amendment 5): dark
// window-class background (#1D1D1D), window created hidden and shown only
// after the first paint is ready. Dark title bar (amendment 5):
// DwmSetWindowAttribute(DWMWA_USE_IMMERSIVE_DARK_MODE), best-effort.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "qcore/error.hpp"
#include "qcore/result.hpp"

namespace qcore::host {

struct window_options {
  std::string title = "QASSIMZ Host";
  int width = 1280;
  int height = 800;
  bool start_fullscreen = false;
};

class window {
 public:
  static qcore::result<window> create(const window_options& options);

  window(const window&) = delete;
  window& operator=(const window&) = delete;
  window(window&&) noexcept;
  window& operator=(window&&) noexcept;
  ~window();

  void show();
  void hide();
  qcore::result<void> set_fullscreen(bool fullscreen);  // borderless fullscreen
  bool is_fullscreen() const;
  std::uint32_t dpi() const;               // GetDpiForWindow
  void* native_handle() const;             // HWND, opaque on purpose
  qcore::result<void> resize_webview(int x, int y, int width, int height);
  void set_close_requested_callback(std::function<void()> callback);
  // Runs the Win32 message loop until WM_QUIT. Returns the process exit code.
  int run_message_loop();

 private:
  window() = default;

  window_options options_;
  void* handle_ = nullptr;  // HWND (opaque here; real type in window.cpp)
  bool fullscreen_ = false;
  std::function<void()> close_requested_callback_;
};

}  // namespace qcore::host
