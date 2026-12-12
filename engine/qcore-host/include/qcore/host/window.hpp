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
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "qcore/error.hpp"
#include "qcore/result.hpp"

namespace qcore::host {

// App identity (Wave 2, item 4): qcore-host carries NO hardcoded app
// name. The title defaults to the neutral "Host"; an empty title falls
// back to that same default in window::create (a bad title must never
// fail window creation). The application sets its own title in its
// options (the QASSIMZ application sets "QASSIMZ Host" in
// apps/qassimz-host, Step 4) — no qcore-host edit is needed to rebrand.
struct window_options {
  std::string title = "Host";
  // Desired CLIENT size (Wave 3, item 6): the window rect is computed
  // from these with AdjustWindowRectExForDpi at creation time, so the
  // usable area is width x height at any DPI. (Before Wave 3 these were
  // passed to CreateWindowExW as the window rect, so the client area
  // came out smaller than requested by the frame.)
  int width = 1280;
  int height = 800;
  bool start_fullscreen = false;
  // Minimum CLIENT size (Step 4): the WM_GETMINMAXINFO track size is
  // the window rect AdjustWindowRectExForDpi computes from these at the
  // window's current DPI, so the usable area never drops below this
  // however the frame scales. Configurable per app (the default
  // 960x600 supersedes Step 3's hardcoded 800x600). The application
  // sets these in its options; qcore-host never assumes a size of its
  // own beyond the defaults here.
  int min_width = 960;
  int min_height = 600;
  // Optional window-state file (Step 4): when set, window::create
  // restores the last saved rect + maximized flag from it (validated
  // against the connected monitors, falling back to the centered
  // default), and the teardown save writes the current rect + maximized
  // flag back to it (atomic temp-file + replace, best-effort). The
  // host computes this path from the app_id-derived app-data folder
  // (%LOCALAPPDATA%\<app_id>\host\window_state.json); when unset, the
  // window always opens centered at the default size and nothing is
  // saved. The path is std::filesystem::path (wide on Windows) so a
  // non-ASCII user folder (e.g. C:\Users\قاسم) survives the round
  // trip — never a narrow std::string here.
  std::optional<std::filesystem::path> state_file;
  // Optional Win32 icon resource id (from the application's .rc file).
  // When set, the window class loads its large and small icons from
  // this resource id (LoadIconW with MAKEINTRESOURCEW); when the
  // resource cannot be loaded, window::create falls back to the system
  // default icon (IDI_APPLICATION) and logs a warning — a missing icon
  // never fails window creation. When unset (the default), NO custom
  // icon is forced: the class uses IDI_APPLICATION exactly as before.
  // The application sets this in its options; qcore-host never assumes
  // a resource id of its own.
  std::optional<std::uint16_t> icon_resource_id;
};

// Pure mirror of the WINDOWPLACEMENT fields the fullscreen restore
// path needs (flags, showCmd, ptMinPosition, ptMaxPosition,
// rcNormalPosition). Plain integers so this header stays free of
// Windows types; window.cpp converts to/from WINDOWPLACEMENT at the
// API boundary. rcDevice is not mirrored (output-only).
struct saved_placement {
  std::uint32_t flags = 0;
  std::int32_t show_cmd = 0;
  std::int32_t min_x = 0;
  std::int32_t min_y = 0;
  std::int32_t max_x = 0;
  std::int32_t max_y = 0;
  std::int32_t normal_left = 0;
  std::int32_t normal_top = 0;
  std::int32_t normal_right = 0;
  std::int32_t normal_bottom = 0;
};

class window {
 public:
  // Creates the window (hidden — the host shows it after the first content
  // is ready, Zero White Flash). Returns
  // result<std::unique_ptr<window>>: the caller owns the window outright
  // (~window() destroys the HWND). The unique_ptr moves out of the result
  // via qcore::result<T>::take_value() (Phase 03 hardening, Wave 1) — the
  // old raw-pointer shape is gone. On failure returns err() and nothing is
  // allocated.
  static qcore::result<std::unique_ptr<window>> create(
      const window_options& options);

  window(const window&) = delete;
  window& operator=(const window&) = delete;
  window(window&&) noexcept;
  window& operator=(window&&) noexcept;
  ~window();

  void show();
  void hide();

  // The native start screen. When the text is non-empty the window paints it
  // itself (WM_PAINT) instead of leaving an empty client area behind a web
  // surface that never arrived; the host sets it when it degrades. Setting an
  // empty string returns the window to its ordinary blank client area.
  void set_placeholder_text(std::wstring text);
  [[nodiscard]] const std::wstring& placeholder_text() const noexcept;
  // REG-197: what to write, as plain integers — no Windows type and no
  // HWND leaves this header (isolation rule, plan §2.1).
  struct state_to_save {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    bool maximized = false;
    // False when there is nothing to save: no state file configured, no
    // native handle, or no frame recorded yet. capture_state_to_save()
    // logs the reason it can act on and stays silent on the two cases
    // that are normal (an embedder with no state file, a window that
    // never became visible).
    bool valid = false;
  };
  // REG-197: the teardown save is two calls, not one, so its file work can
  // be bounded. capture_state_to_save() MUST run on the thread that owns the
  // window, and the monitor query is the whole reason: for a maximized or
  // minimized window it calls MonitorFromWindow/GetMonitorInfoW, which is the
  // same kind of window call REG-191 took off the save path. It stays on the
  // owning thread rather than moving to a helper in the name of bounding the
  // save. It reads the REG-191 frame snapshot and sends the window no message;
  // the snapshot is what keeps the capture free of synchronous messages, not
  // what would let it run elsewhere. That query is the one unbounded call left
  // on the capture side: on the UI thread, under no deadline, and closing it
  // is a change to the snapshot's shape (record the monitor rects there)
  // rather than to this one. Never throws.
  [[nodiscard]] state_to_save capture_state_to_save() noexcept;
  // REG-197: the write's outcome, returned rather than logged.
  enum class state_write_outcome : std::uint8_t {
    written,
    nothing_to_write,       // no state file, or nothing valid to write
    // REG-198: the save never creates or secures the state file's parent
    // directory; host::create() provisions it at start. These three say why
    // the parent could not be used, so a failed query is not reported as a
    // missing directory.
    directory_missing,         // nothing at the parent path
    directory_not_a_directory,  // something is there and it is not a directory
    directory_reparse_point,   // the parent or an ancestor is a junction/symlink
    directory_query_failed,    // the query failed; code = the error value
    temp_open_failed,
    temp_write_failed,
    replace_failed,  // code = the Win32 error from MoveFileExW
    // Something was thrown that is not a filesystem error: an allocation
    // failure, or a std::system_error the overload does not convert. It is
    // its own value rather than folded into temp_write_failed, because a
    // record whose job is to say why must not say the wrong why.
    write_threw,
  };
  // REG-197: `code` is the Win32 error for replace_failed and the error value
  // for directory_query_failed; 0 otherwise.
  struct state_write_result {
    state_write_outcome outcome = state_write_outcome::nothing_to_write;
    int code = 0;
  };
  // Minimum client size (Step 4): the Win32 window procedure is a free
  // function and cannot read the private options_, so the
  // WM_GETMINMAXINFO handler reads the configured minimum through
  // these. Plain ints — no Windows types in this header (isolation
  // rule, plan §2.1).
  int min_client_width() const;
  int min_client_height() const;
  qcore::result<void> set_fullscreen(bool fullscreen);  // borderless fullscreen
  bool is_fullscreen() const;
  std::uint32_t dpi() const;               // GetDpiForWindow
  void* native_handle() const;             // HWND, opaque on purpose
  qcore::result<void> resize_webview(int x, int y, int width, int height);
  void set_close_requested_callback(std::function<void()> callback);
  void set_webview_resize_callback(
      std::function<void(int x, int y, int width, int height)> callback);
  void set_webview_visibility_callback(
      std::function<void(bool visible)> callback);
  void set_webview_focus_callback(std::function<void()> callback);
  void set_timer_callback(std::function<void()> callback);
  // Timer callback receiving the Win32 timer id (WM_TIMER wParam) so the
  // host can dispatch multiple timers (memory sampling vs activation poll).
  void set_timer_id_callback(
      std::function<void(std::uintptr_t timer_id)> callback);
  // App-defined messages (Phase 06): the host posts one to move
  // work out of the timer callback into the message loop proper
  // (degradation delivery). post_app_message queues WM_APP + id;
  // the callback runs on the UI thread when the loop dispatches
  // it — never inside a timer handler.
  void set_app_message_callback(
      std::function<void(std::uint32_t id)> callback);
  void post_app_message(std::uint32_t id);
  // End-of-session callback (Wave 3, item 7b): invoked from
  // handle_window_message on WM_ENDSESSION with wParam TRUE only (the
  // session really is ending; a FALSE wParam means the end was cancelled
  // and this is not called). The callback must do synchronous cleanup
  // only — the host closes the WebView2 controller and flushes the logs
  // — and return promptly: the window procedure returns TRUE right after
  // it. Never starts async work, never waits on the WebView2 async
  // chain, never posts quit (the process is exiting anyway).
  void set_end_session_callback(std::function<void()> callback);
  // One window message as plain integers (message id + wParam), grouped
  // so the two values cannot be swapped at a call site (run #30:
  // bugprone-easily-swappable-parameters). Windows types still never
  // appear here (isolation rule, §2.1).
  struct window_message {
    unsigned message;
    unsigned long long w_param;
  };
  // Window-procedure entry point (implemented in window.cpp). The Win32
  // window procedure is a free function: it cannot call private members,
  // and Windows types may not appear in this header (isolation rule,
  // plan §2.1), so the procedure does the Win32 work (rects, styles) and
  // forwards the message id + wParam here as plain integers for the
  // callback dispatch. Not part of the host contract — the host never
  // calls this directly.
  void handle_window_message(window_message message);
  // REG-191: records the frame the window reports (placement + rect) for
  // capture_state_to_save() to read. MUST be called on the thread that owns the
  // window — the window procedure does, on every move, resize, show and
  // position change, and create() does once. Calling it from another
  // thread reintroduces exactly the unbounded cross-thread read this
  // exists to remove.
  void record_frame_snapshot() noexcept;
  // Runs the Win32 message loop until WM_QUIT. Returns the process exit code.
  int run_message_loop();

 private:
  window() = default;

  window_options options_;
  void* handle_ = nullptr;  // HWND (opaque here; real type in window.cpp)
  // Non-empty only while the host is degraded; painted by WM_PAINT.
  std::wstring placeholder_text_;
  bool fullscreen_ = false;
  // True when the restored state said maximized (Step 4): show() then
  // uses SW_SHOWMAXIMIZED instead of SW_SHOW. Set once in create()
  // from the loaded state file; false on first launch.
  bool start_maximized_ = false;
  std::function<void()> close_requested_callback_;
  std::function<void(int x, int y, int width, int height)>
      webview_resize_callback_;
  std::function<void(bool visible)> webview_visibility_callback_;
  std::function<void()> webview_focus_callback_;
  std::function<void()> timer_callback_;
  std::function<void(std::uintptr_t timer_id)> timer_id_callback_;
  std::function<void(std::uint32_t id)> app_message_callback_;
  std::function<void()> end_session_callback_;
  // Saved placement for borderless fullscreen, as a pure mirror of
  // the WINDOWPLACEMENT fields the restore path needs (Windows types
  // may not appear in this header — window.cpp converts at the
  // Get/SetWindowPlacement boundary; rcDevice is deliberately not
  // mirrored, it is output-only). Value + flag instead of a heap
  // allocation (PR D: MSVC /analyze C28182 on the old
  // new(std::nothrow) shape — no allocation, no warning, and the
  // OOM path at fullscreen entry disappears with it).
  // has_saved_placement_ is true exactly while fullscreen_ is true.
  saved_placement fullscreen_placement_;
  bool has_saved_placement_ = false;

  // REG-191: the frame the window last reported, in plain integers so no
  // Windows type appears in this header. The window thread writes it
  // (WM_MOVE / WM_SIZE / WM_SHOWWINDOW / WM_WINDOWPOSCHANGED, and once
  // after creation); capture_state_to_save() reads this copy instead of asking the
  // window for its placement. GetWindowPlacement and GetWindowRect are
  // synchronous messages into the thread that owns the window and block
  // with no timeout when that thread is not pumping, so a capture that called
  // them could hold teardown open until the watchdog killed the process.
  // Reading a copy cannot block at all; the price is a frame that is at most
  // one resize stale, which a best-effort restore does not mind.
  //
  // What this snapshot does NOT do is make the capture safe to run off the
  // owning thread. The capture still has to run there, because for a maximized
  // or minimized window it asks the window for its monitor (MonitorFromWindow
  // / GetMonitorInfoW), and that query is a window call. The snapshot removes
  // the synchronous message calls from the capture; the owning-thread
  // requirement stands on the monitor query, which is the one call left on
  // that side and is unbounded in principle (see REG-197).
  struct frame_snapshot {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t width = 0;
    std::int32_t height = 0;
    std::int32_t normal_left = 0;
    std::int32_t normal_top = 0;
    std::int32_t normal_right = 0;
    std::int32_t normal_bottom = 0;
    std::int32_t show_cmd = 0;
    bool valid = false;
  };
  mutable std::mutex frame_mutex_;
  frame_snapshot frame_;
};

// REG-197: writes `state` to `state_file` atomically (temp file + replace) and
// returns what happened. A free function of its arguments on purpose: it holds
// no window, no host object and no logger reference, so the caller may run it
// on a helper thread and abandon it on a deadline without a detached thread
// touching anything the process is tearing down. It logs nothing; the caller
// logs the result after the bound has returned or expired. Never throws.
[[nodiscard]] window::state_write_result write_window_state_file(
    const std::filesystem::path& state_file,
    window::state_to_save state) noexcept;

}  // namespace qcore::host
