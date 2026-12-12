// qcore::host::window — Win32 window wrapper (Phase 3, Step 3).
//
// The only translation unit (besides the WebView2 adapter) that touches
// Win32 directly. All SDK headers arrive through exactly one include —
// detail/webview2_include.hpp (isolation rule, plan §2.1); no <windows.h>,
// <WebView2.h>, or <wil/...> include appears here directly, and none
// appears in any public header.
//
// Behaviour contract (plan §5.1, §6.4):
//   * Created HIDDEN (no WS_VISIBLE) — Zero White Flash: the host shows
//     the window only after the first content is ready (show()).
//   * Window-class background is a solid #1D1D1D brush (dark gray);
//     dark title bar via DWMWA_USE_IMMERSIVE_DARK_MODE,
//     best-effort (failure ignored — older Windows).
//   * WM_CLOSE invokes the close-requested callback and returns 0 — the
//     window is NOT destroyed here; safe shutdown owns destruction.
//   * WM_DESTROY deliberately does NOT call PostQuitMessage: the host
//     posts quit itself with the process exit code after teardown
//     (PostQuitMessage(exit_code)) — that is how the exit code travels
//     out of run_message_loop().
//   * WM_DPICHANGED repositions/resizes to the suggested rect (the
//     manifest declares Per-Monitor V2 — SetProcessDpiAwarenessContext
//     is NEVER called at runtime) and rescales the WebView bounds.
//   * CREATION DPI (Wave 3, item 6): options.width/height are the desired
//     CLIENT size; the window rect passed to CreateWindowExW comes from
//     AdjustWindowRectExForDpi at the system DPI (GetDpiForSystem), and
//     the WM_GETMINMAXINFO minimum is the configured CLIENT minimum
//     (960x600 by default, Step 4) adjusted the same way at the
//     window's current DPI (GetDpiForWindow). A window that lands on a
//     different-DPI monitor is corrected after creation by
//     WM_DPICHANGED, as before.
//     AdjustWindowRectExForDpi needs Windows 10 1607+: it is resolved
//     with GetProcAddress and the fallback is plain AdjustWindowRectEx
//     (96-DPI frame metrics) — never a hard failure, never a link-time
//     dependency on a 1607+ import.
//   * WM_SETFOCUS forwards keyboard focus to the WebView (Wave 3,
//     item 7a — verified end-to-end: WndProc -> handle_window_message
//     -> webview_focus_callback_ -> host -> webview::focus() ->
//     controller MoveFocus(PROGRAMMATIC)).
//   * WM_ENDSESSION (Wave 3, item 7b): wParam TRUE (the session really
//     is ending) runs the end-session callback — the host closes the
//     WebView2 controller synchronously and flushes the logs — and the
//     procedure returns TRUE promptly; wParam FALSE means the session
//     end was cancelled and nothing is cleaned up. WM_QUERYENDSESSION
//     is deliberately NOT handled: DefWindowProc consents (TRUE), and
//     cleanup belongs in WM_ENDSESSION, not in the query.
//   * UTF-8 (Wave 3, item 5): the window title goes through the shared
//     detail/utf8.hpp helper (utf8_to_wide); the old local copy is gone.
//     A bad title falls back to "Host" with a warning — a bad title must
//     never fail window creation.
//   * Borderless fullscreen (WS_OVERLAPPEDWINDOW -> WS_POPUP) saves the
//     WINDOWPLACEMENT and restores it on exit; idempotent.
//   * Window state (Step 4): when options.state_file is set, create()
//     restores the last saved rect + maximized flag from it (validated
//     against the connected monitors, falling back to the centered
//     default); the teardown save writes the current rect + maximized flag
//     back atomically (temp file + replace, best-effort), called by
//     the host during shutdown while the HWND is still valid.
//   * One UI thread, STA (plan §2.2): every call here runs on the UI
//     thread; no thread-safety is added — the host guarantees it.
//   * No exceptions cross the boundary: every fallible operation returns
//     qcore::result; callbacks are std::function members, empty = no-op,
//     and an empty callback is never invoked.

#include "detail/log_best_effort.hpp"
#include "detail/state_directory.hpp"
#include "detail/utf8.hpp"
#include "detail/webview2_include.hpp"
#include "detail/window_geometry.hpp"
#include "detail/window_state.hpp"

#include "qcore/host/host.hpp"  // Only for the kExit* process exit codes:
                                // run_message_loop()'s GetMessageW-failure
                                // return is a process exit code
                                // (kExitStartupFailure). window.cpp owns no
                                // host state.
#include "qcore/host/window.hpp"

#include "qcore/logging.hpp"
#include "qcore/security/process_hardening.hpp"

#include <cstdint>
#include <fstream>
#include <iterator>
#include <memory>
#include <new>
#include <string>
#include <utility>
#include <vector>

namespace qcore::host {

namespace {

// DWMWA_USE_IMMERSIVE_DARK_MODE is 20; guard with #ifndef in case an
// older SDK header lacks it (best-effort dark title bar, amendment 5).
#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif

// ---------------------------------------------------------------------------
// Constants + small helpers (anonymous namespace — no globals, no new API).
// ---------------------------------------------------------------------------

// The window class name (wide: RegisterClassExW / CreateWindowExW).
// Neutral: qcore-host carries no app name — the class name identifies
// the library, not the application.
inline constexpr wchar_t kClassName[] = L"QCORE_HOST_WINDOW";

// Minimum window size, enforced in WM_GETMINMAXINFO (plan §5.1).
// This is a CLIENT-area minimum (Wave 3, item 6): the track size handed
// to Windows is the window rect AdjustWindowRectExForDpi computes from
// it at the window's current DPI, so the usable area is never smaller
// than the configured minimum however the frame scales. The minimum
// itself lives in window_options (min_width/min_height, 960x600 by
// default, Step 4) — there is no file-scope constant anymore, and the
// WndProc reads it through the public min_client_*() getters (a free
// function cannot read the private options_).

// Zero White Flash: the window-class background is dark gray #1D1D1D,
// matching the UI background.
inline constexpr COLORREF kDarkBackground = RGB(0x1D, 0x1D, 0x1D);

// Source tag for every log record from this file.
inline constexpr const char* kLogSource = "host.window";

void log_window(qcore::logging::level severity, const std::string& message) {
  qcore::logging::logger::instance().log(severity, message, kLogSource);
}

// Every error from this file carries category "host.window".
qcore::error make_window_error(int code, const std::string& message) {
  return qcore::make_error(code, message, "host.window");
}

// A failed Win32 call: "<context> (Win32 error <code>)", kInternal.
qcore::error win32_error(const std::string& context, DWORD code) {
  return make_window_error(
      qcore::errors::kInternal,
      context + " (Win32 error " + std::to_string(code) + ")");
}

// Converts an HWND stored as an opaque void* back to its real type.
// (The public header must not name Windows types — isolation rule, §2.1.)
HWND to_hwnd(void* handle) { return static_cast<HWND>(handle); }

// Converts between the pure saved_placement mirror (window.hpp) and
// the Win32 WINDOWPLACEMENT at the API boundary (PR D: value + flag
// replaces the heap-owned placement, so MSVC /analyze C28182 on the
// old new(std::nothrow) shape is gone structurally). rcDevice is
// output-only and deliberately not mirrored.
saved_placement to_saved_placement(const WINDOWPLACEMENT& placement) {
  saved_placement saved;
  saved.flags = placement.flags;
  saved.show_cmd = static_cast<std::int32_t>(placement.showCmd);
  saved.min_x = static_cast<std::int32_t>(placement.ptMinPosition.x);
  saved.min_y = static_cast<std::int32_t>(placement.ptMinPosition.y);
  saved.max_x = static_cast<std::int32_t>(placement.ptMaxPosition.x);
  saved.max_y = static_cast<std::int32_t>(placement.ptMaxPosition.y);
  saved.normal_left = static_cast<std::int32_t>(placement.rcNormalPosition.left);
  saved.normal_top = static_cast<std::int32_t>(placement.rcNormalPosition.top);
  saved.normal_right =
      static_cast<std::int32_t>(placement.rcNormalPosition.right);
  saved.normal_bottom =
      static_cast<std::int32_t>(placement.rcNormalPosition.bottom);
  return saved;
}

WINDOWPLACEMENT to_window_placement(const saved_placement& saved) {
  WINDOWPLACEMENT placement{};
  placement.length = sizeof(placement);
  placement.flags = saved.flags;
  placement.showCmd = static_cast<UINT>(saved.show_cmd);
  placement.ptMinPosition.x = static_cast<LONG>(saved.min_x);
  placement.ptMinPosition.y = static_cast<LONG>(saved.min_y);
  placement.ptMaxPosition.x = static_cast<LONG>(saved.max_x);
  placement.ptMaxPosition.y = static_cast<LONG>(saved.max_y);
  placement.rcNormalPosition.left = static_cast<LONG>(saved.normal_left);
  placement.rcNormalPosition.top = static_cast<LONG>(saved.normal_top);
  placement.rcNormalPosition.right = static_cast<LONG>(saved.normal_right);
  placement.rcNormalPosition.bottom = static_cast<LONG>(saved.normal_bottom);
  return placement;
}

// ---------------------------------------------------------------------------
// DPI helpers (Wave 3, item 6).
//
// AdjustWindowRectExForDpi (Windows 10 1607+) converts a desired CLIENT
// rect into the WINDOW rect (frame + title bar included) at a given DPI.
// It is resolved with GetProcAddress on every call — no link-time
// dependency on a 1607+ import — and the fallback on older systems is
// plain AdjustWindowRectEx (96-DPI frame metrics). GetProcAddress is
// cheap and this runs once per window creation and once per
// WM_GETMINMAXINFO, so no caching (no globals in this file).
// ---------------------------------------------------------------------------

using adjust_window_rect_ex_for_dpi_fn = BOOL(WINAPI*)(LPRECT, DWORD, BOOL,
                                                      DWORD, UINT);

adjust_window_rect_ex_for_dpi_fn adjust_rect_for_dpi_fn() {
  const HMODULE user32 = GetModuleHandleW(L"user32.dll");
  if (user32 == nullptr) {
    return nullptr;
  }
  return reinterpret_cast<adjust_window_rect_ex_for_dpi_fn>(
      GetProcAddress(user32, "AdjustWindowRectExForDpi"));
}

// The system DPI (GetDpiForSystem, Windows 10 1607+); 96 (100% scaling)
// when the API is unavailable. This is the DPI used BEFORE the window
// exists: a window created on a different-DPI monitor is corrected
// after creation by WM_DPICHANGED, which hands us the suggested rect.
unsigned int system_dpi() {
  const HMODULE user32 = GetModuleHandleW(L"user32.dll");
  if (user32 == nullptr) {
    return 96;
  }
  using get_dpi_for_system_fn = UINT (WINAPI*)();
  const auto fn = reinterpret_cast<get_dpi_for_system_fn>(
      GetProcAddress(user32, "GetDpiForSystem"));
  if (fn == nullptr) {
    return 96;
  }
  const UINT dpi = fn();
  return dpi == 0 ? 96 : dpi;
}

// One client-size request, grouped so the adjacent integers cannot be
// swapped at a call site (run #30: bugprone-easily-swappable-parameters).
struct client_rect_request {
  int client_width;
  int client_height;
  DWORD style;
  DWORD ex_style;
  unsigned int dpi;
};

// Converts a desired CLIENT size into the WINDOW rect at `dpi` (frame +
// title bar included). Best-effort: if the adjustment itself fails, the
// unadjusted client rect is returned and a warning is logged — a DPI
// failure must never fail window creation.
RECT client_rect_to_window_rect(client_rect_request request) {
  RECT rect{0, 0, request.client_width, request.client_height};
  BOOL adjusted = FALSE;
  const auto fn = adjust_rect_for_dpi_fn();
  if (fn != nullptr) {
    adjusted = fn(&rect, request.style, FALSE, request.ex_style, request.dpi);
  } else {
    adjusted = AdjustWindowRectEx(&rect, request.style, FALSE, request.ex_style);
  }
  if (adjusted == FALSE) {
    log_window(qcore::logging::level::warning,
               "AdjustWindowRectEx(ForDpi) failed (Win32 error " +
                   std::to_string(GetLastError()) +
                   "); using the unadjusted rect");
    rect.left = 0;
    rect.top = 0;
    rect.right = request.client_width;
    rect.bottom = request.client_height;
  }
  return rect;
}

// Resizes the WebView to the window's current client rect through the
// public resize_webview() (which invokes the stored resize callback, or
// no-ops when the host has not wired one yet). No-op while the window has
// no HWND yet — this runs during CreateWindowExW, before create() has
// stored the handle.
void resize_webview_to_client_rect(window& self) {
  void* handle = self.native_handle();
  if (handle == nullptr) {
    return;
  }
  RECT client{};
  if (GetClientRect(to_hwnd(handle), &client) == 0) {
    log_window(qcore::logging::level::warning,
               "GetClientRect failed (Win32 error " +
                   std::to_string(GetLastError()) + ")");
    return;
  }
  static_cast<void>(self.resize_webview(0, 0, client.right - client.left,
                                        client.bottom - client.top));
}

// (Re-)points an HWND's GWLP_USERDATA at `self`. The window object is
// movable (move ctor/assignment), so every move must re-point the stored
// pointer — otherwise WndProc would call into a moved-from object.
// Best-effort only: this runs from noexcept move operations, so a failure
// is logged, not reported.
void repoint_userdata(HWND hwnd, window* self) {
  SetLastError(0);
  if (SetWindowLongPtrW(hwnd, GWLP_USERDATA,
                        reinterpret_cast<LONG_PTR>(self)) == 0) {
    const DWORD code = GetLastError();
    if (code != 0) {
      // Runs from noexcept move operations: the log itself must not throw
      // (run #30: bugprone-exception-escape).
      detail::log_best_effort_noexcept([code] {
        log_window(qcore::logging::level::warning,
                   "SetWindowLongPtrW(GWLP_USERDATA) failed (Win32 error " +
                       std::to_string(code) + ")");
      });
    }
  }
}

// Win32 ABI casts, in one place: LPARAM / LONG_PTR are integer-typed by
// the ABI, and the pointed-to types are fixed by the message contract
// (WM_NCCREATE -> CREATESTRUCTW, GWLP_USERDATA -> window*,
// WM_GETMINMAXINFO -> MINMAXINFO, WM_DPICHANGED -> RECT). The single
// NOLINT below is justified by that ABI requirement (run #30); the other
// reinterpret_cast uses in this file are ptr-to-int, which the check
// does not flag.
template <typename T>
T* lparam_to_ptr(LPARAM value) noexcept {
  // NOLINTNEXTLINE(performance-no-int-to-ptr,bugprone-int-to-pointer-cast)
  return reinterpret_cast<T*>(value);
}

template <typename T>
T* userdata_to_ptr(LONG_PTR value) noexcept {
  return lparam_to_ptr<T>(static_cast<LPARAM>(value));
}

// ---------------------------------------------------------------------------
// Window state (Step 4): monitor enumeration + state-file I/O.
//
// The geometry itself is pure (detail/window_geometry.hpp,
// detail/window_state.hpp); the helpers here are the Win32 boundary:
// enumerate monitors, read the state file, and convert between RECT and
// detail::window_rect. All of them are best-effort: a failure yields
// "no monitors" / "no state", and the caller falls back to the centered
// default.
// ---------------------------------------------------------------------------

detail::window_rect rect_to_window_rect(const RECT& rect) {
  return detail::window_rect{rect.left, rect.top, rect.right - rect.left,
                             rect.bottom - rect.top};
}

// EnumDisplayMonitors callback: appends one work area per monitor,
// primary monitor first (the resolve step centers the first-launch
// default on areas[0]).
BOOL CALLBACK enum_monitors_callback(HMONITOR monitor, HDC /*dc*/,
                                    LPRECT /*rect*/, LPARAM data) {
  auto* areas = lparam_to_ptr<std::vector<detail::work_area>>(data);
  if (areas == nullptr || monitor == nullptr) {
    return TRUE;
  }
  MONITORINFO info{};
  info.cbSize = sizeof(info);
  if (GetMonitorInfoW(monitor, &info) == 0) {
    return TRUE;  // Skip this monitor; the others still count.
  }
  const detail::work_area area{info.rcWork.left, info.rcWork.top,
                               info.rcWork.right - info.rcWork.left,
                               info.rcWork.bottom - info.rcWork.top};
  if ((info.dwFlags & MONITORINFOF_PRIMARY) != 0) {
    areas->insert(areas->begin(), area);
  } else {
    areas->push_back(area);
  }
  return TRUE;
}

std::vector<detail::work_area> enumerate_work_areas() {
  std::vector<detail::work_area> areas;
  // The vector's address is passed as LPARAM; EnumDisplayMonitors runs
  // synchronously, so it cannot outlive this call.
  static_cast<void>(EnumDisplayMonitors(
      nullptr, nullptr, enum_monitors_callback,
      reinterpret_cast<LPARAM>(&areas)));
  return areas;
}

// Reads + parses the state file. Missing file, unreadable file, or
// invalid contents all mean "no saved state" (first-launch behaviour).
std::optional<detail::window_state> load_window_state(
    const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return std::nullopt;
  }
  const std::string text{std::istreambuf_iterator<char>(in),
                         std::istreambuf_iterator<char>()};
  if (in.bad()) {
    return std::nullopt;
  }
  return detail::parse_window_state(text);
}

// The monitor a window is on: its full rect + work area (both in screen
// coordinates). Nullopt when the monitor cannot be resolved.
struct monitor_rects {
  detail::window_rect monitor;
  detail::work_area work;
};

std::optional<monitor_rects> monitor_rects_for_window(HWND hwnd) {
  const HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
  if (monitor == nullptr) {
    return std::nullopt;
  }
  MONITORINFO info{};
  info.cbSize = sizeof(info);
  if (GetMonitorInfoW(monitor, &info) == 0) {
    return std::nullopt;
  }
  return monitor_rects{
      rect_to_window_rect(info.rcMonitor),
      detail::work_area{info.rcWork.left, info.rcWork.top,
                        info.rcWork.right - info.rcWork.left,
                        info.rcWork.bottom - info.rcWork.top}};
}

// The window procedure. Plumbing only: WM_NCCREATE stores the window
// pointer (from CreateWindowExW's lpCreateParams) in GWLP_USERDATA;
// WM_NCDESTROY clears it again. The pointer never escapes into a context
// that can outlive the window: the HWND is destroyed by ~window(), and
// DestroyWindow sends WM_NCDESTROY synchronously, so GWLP_USERDATA is
// cleared before the window object can be destroyed. All callback
// dispatch goes through window::handle_window_message() (public, plain
// integers) — a free function cannot call private members, and Windows
// types may not appear in the public header.
LRESULT CALLBACK window_wnd_proc(HWND hwnd, UINT message, WPARAM w_param,
                                 LPARAM l_param) {
  if (message == WM_NCCREATE) {
    const auto* create = lparam_to_ptr<CREATESTRUCTW>(l_param);
    // HOST-06: a null lParam must not crash the window procedure.
    if (create == nullptr) {
      return DefWindowProcW(hwnd, message, w_param, l_param);
    }
    auto* self = static_cast<window*>(create->lpCreateParams);
    if (self == nullptr) {
      return DefWindowProcW(hwnd, message, w_param, l_param);
    }
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    return DefWindowProcW(hwnd, message, w_param, l_param);
  }

  auto* self =
      userdata_to_ptr<window>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  if (self == nullptr) {
    return DefWindowProcW(hwnd, message, w_param, l_param);
  }

  switch (message) {
    case WM_PAINT: {
      // The native start screen. Empty text means the ordinary blank client
      // area (the web surface owns it); non-empty means the host degraded and
      // this window is the only thing the user has to look at.
      PAINTSTRUCT paint{};
      HDC dc = BeginPaint(hwnd, &paint);
      if (dc != nullptr) {
        const std::wstring& text = self->placeholder_text();
        if (!text.empty()) {
          RECT client{};
          if (GetClientRect(hwnd, &client) != 0) {
            SetBkMode(dc, TRANSPARENT);
            DrawTextW(dc, text.c_str(), -1, &client,
                      DT_CENTER | DT_VCENTER | DT_WORDBREAK | DT_NOPREFIX);
          }
        }
        EndPaint(hwnd, &paint);
      }
      return 0;
    }
    case WM_GETMINMAXINFO: {
      // Wave 3, item 6: the minimum is a CLIENT minimum — the track
      // size is the window rect AdjustWindowRectExForDpi computes from
      // it at the window's CURRENT DPI (GetDpiForWindow), with the
      // window's actual style/ex-style, so the usable area stays at the
      // configured minimum at any scaling. The minimum comes from the
      // window options (960x600 by default, Step 4), read through the
      // public getters — a free function cannot read the private
      // options_.
      auto* info = lparam_to_ptr<MINMAXINFO>(l_param);
      if (info == nullptr) {
        return 0;
      }
      const unsigned int dpi = GetDpiForWindow(hwnd);
      const DWORD style =
          static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE));
      const DWORD ex_style =
          static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE));
      const RECT min_rect = client_rect_to_window_rect(
          {self->min_client_width(), self->min_client_height(), style,
           ex_style, dpi == 0 ? 96 : dpi});
      info->ptMinTrackSize.x = min_rect.right - min_rect.left;
      info->ptMinTrackSize.y = min_rect.bottom - min_rect.top;
      return 0;
    }
    case WM_DPICHANGED: {
      // The manifest declares Per-Monitor V2, so the system hands us the
      // suggested rect for the new DPI — adopt it verbatim.
      const auto* suggested = lparam_to_ptr<RECT>(l_param);
      if (suggested == nullptr) {
        return 0;
      }
      const int width = suggested->right - suggested->left;
      const int height = suggested->bottom - suggested->top;
      if (SetWindowPos(hwnd, nullptr, suggested->left, suggested->top, width,
                       height, SWP_NOZORDER | SWP_NOACTIVATE) == 0) {
        log_window(qcore::logging::level::warning,
                   "SetWindowPos failed on WM_DPICHANGED (Win32 error " +
                       std::to_string(GetLastError()) + ")");
      }
      log_window(qcore::logging::level::info,
                 "DPI changed to " + std::to_string(LOWORD(w_param)) + "x" +
                     std::to_string(HIWORD(w_param)));
      self->handle_window_message({message, w_param});
      return 0;
    }
    case WM_MOVE:
    case WM_SHOWWINDOW:
    case WM_WINDOWPOSCHANGED: {
      // REG-191: the window thread is the only thread allowed to ask the
      // window for its frame, so it records the frame here.
      self->record_frame_snapshot();
      return DefWindowProcW(hwnd, message, w_param, l_param);
    }
    case WM_SIZE:
    case WM_SETFOCUS:
    case WM_TIMER:
    case WM_CLOSE: {
      if (message == WM_SIZE) {
        self->record_frame_snapshot();
      }
      self->handle_window_message({message, w_param});
      return 0;
    }
    case WM_ENDSESSION: {
      // Wave 3, item 7b: the session is ending (wParam TRUE) or the end
      // was cancelled (wParam FALSE — handle_window_message only runs
      // the cleanup callback for TRUE). Returns TRUE: processed, the
      // session may end. The handler must return promptly — the host's
      // callback does synchronous cleanup only (close the WebView2
      // controller, flush the logs), starts no async work, and never
      // waits on the WebView2 async chain.
      self->handle_window_message({message, w_param});
      return TRUE;
    }
    case WM_DESTROY: {
      // F-02 (load-bearing): WM_DESTROY and WM_NCDESTROY must never
      // invoke a host callback. host::release_window() holds the
      // non-recursive window_handle_mutex_ across window_.reset(),
      // i.e. across DestroyWindow, which delivers these messages
      // synchronously — a host callback here that touched the host
      // (request_shutdown locks the same mutex) would deadlock.
      // The safety of that lock hold rests entirely on this case
      // staying callback-free; see host.hpp window_handle_mutex_.
      //
      // Deliberately NO PostQuitMessage here. The host owns shutdown:
      // after the WebView2 controller is closed and the window destroyed,
      // the host posts quit itself with the process exit code
      // (PostQuitMessage(exit_code)) — that is how the exit code travels
      // out of run_message_loop(). Posting quit here would cut teardown
      // short and lose the exit code.
      return 0;
    }
    case WM_NCDESTROY: {
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
      return DefWindowProcW(hwnd, message, w_param, l_param);
    }
    default: {
      if (message >= WM_APP && message < WM_APP + 0x100U) {
        self->handle_window_message({message, w_param});
        return 0;
      }
      return DefWindowProcW(hwnd, message, w_param, l_param);
    }
  }
}

}  // namespace

// ---------------------------------------------------------------------------
// Creation
// ---------------------------------------------------------------------------

qcore::result<std::unique_ptr<window>> window::create(const window_options& options) {
  if (options.width <= 0 || options.height <= 0) {
    return qcore::result<std::unique_ptr<window>>::err(make_window_error(
        qcore::errors::kInvalidArgument,
        "window width and height must be positive (got " +
            std::to_string(options.width) + "x" +
            std::to_string(options.height) + ")"));
  }

  const HINSTANCE module = GetModuleHandleW(nullptr);
  if (module == nullptr) {
    return qcore::result<std::unique_ptr<window>>::err(
        win32_error("GetModuleHandleW failed", GetLastError()));
  }

  // Dark class background (#1D1D1D) — Zero White Flash. On success the
  // brush belongs to the window class for the life of the process (single
  // instance only) and is intentionally never deleted; on any failure
  // below it is released again.
  HBRUSH background = CreateSolidBrush(kDarkBackground);
  if (background == nullptr) {
    return qcore::result<std::unique_ptr<window>>::err(
        win32_error("CreateSolidBrush failed", GetLastError()));
  }

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.style = CS_HREDRAW | CS_VREDRAW;
  wc.lpfnWndProc = &window_wnd_proc;
  wc.cbClsExtra = 0;
  wc.cbWndExtra = 0;
  wc.hInstance = module;
  // Icon (Wave 2, item 4): when the app set icon_resource_id, the class
  // icon comes from that resource; a missing resource falls back to the
  // system default icon with a warning, never a creation failure. When
  // unset, no custom icon is forced — IDI_APPLICATION, as before.
  HICON app_icon = nullptr;
  if (options.icon_resource_id.has_value()) {
    app_icon = LoadIconW(
        module, MAKEINTRESOURCEW(options.icon_resource_id.value()));
    if (app_icon == nullptr) {
      log_window(qcore::logging::level::warning,
                 "icon resource " +
                     std::to_string(options.icon_resource_id.value()) +
                     " not found; using the default icon");
    }
  }
  // IDI_APPLICATION / IDC_ARROW are MAKEINTRESOURCE constants: they
  // resolve to LPWSTR only when UNICODE is defined (qcore-host defines
  // UNICODE/_UNICODE in CMakeLists.txt). Without it they are LPSTR and
  // LoadIconW/LoadCursorW fail with C2664 (run #29) — no cast needed.
  wc.hIcon = app_icon != nullptr
                 ? app_icon
                 : LoadIconW(nullptr, IDI_APPLICATION);
  wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
  wc.hbrBackground = background;
  wc.lpszMenuName = nullptr;
  wc.lpszClassName = kClassName;
  wc.hIconSm = app_icon;

  if (RegisterClassExW(&wc) == 0) {
    const DWORD code = GetLastError();
    if (code == ERROR_CLASS_ALREADY_EXISTS) {
      // Single instance only: the class is already registered (a previous
      // window in this process). The brush we just created was not adopted
      // by the class, so release it and proceed.
      static_cast<void>(DeleteObject(background));
      log_window(qcore::logging::level::debug,
                 "window class already registered; reusing it");
    } else {
      static_cast<void>(DeleteObject(background));
      return qcore::result<std::unique_ptr<window>>::err(
          win32_error("RegisterClassExW failed", code));
    }
  }

  // Heap-owned from the start: CreateWindowExW stores this pointer in
  // GWLP_USERDATA (WM_NCCREATE), so the object must never move afterwards
  // — a unique_ptr gives it a stable address, and the unique_ptr is moved
  // out of the result at the end (see the create() comment in window.hpp).
  // `new` (not make_unique): the default ctor is private, and only this
  // member function — not std::make_unique — may call it. nothrow: this
  // file never lets an exception cross the boundary.
  auto instance = std::unique_ptr<window>(new (std::nothrow) window());
  if (instance == nullptr) {
    return qcore::result<std::unique_ptr<window>>::err(make_window_error(
        qcore::errors::kInternal, "out of memory creating the window"));
  }
  instance->options_ = options;

  // Created HIDDEN (no WS_VISIBLE) — Zero White Flash: the host shows the
  // window only after the first content is ready (show()). An empty
  // title falls back to the neutral default "Host" (window.hpp). The
  // title goes through the shared detail/utf8 helper (Wave 3, item 5):
  // on invalid UTF-8 the default title is used with a warning — a bad
  // title must never fail window creation.
  const std::string title_text =
      options.title.empty() ? "Host" : options.title;
  std::wstring title;
  const qcore::result<std::wstring> title_wide =
      detail::utf8_to_wide(title_text);
  if (title_wide.has_value()) {
    title = title_wide.value();
  } else {
    log_window(qcore::logging::level::warning,
               "window title is not valid UTF-8; using the default title");
    title = L"Host";
  }
  // Wave 3, item 6: options.width/height are the desired CLIENT size —
  // the window rect comes from AdjustWindowRectExForDpi at the system
  // DPI, so the usable area is options.width x options.height at any
  // scaling. (A window that lands on a different-DPI monitor is
  // corrected after creation by WM_DPICHANGED, as before.)
  //
  // Step 4: restore-or-default. The default window rect is centered on
  // the primary monitor; a saved state (when options.state_file is set
  // and parses) is kept only if it is still visible on a connected
  // monitor — otherwise the centered default wins. The resolved rect is
  // passed to CreateWindowExW explicitly (no CW_USEDEFAULT): the
  // position is part of the restored state.
  const unsigned int creation_dpi = system_dpi();
  const RECT default_window_rect = client_rect_to_window_rect(
      {options.width, options.height, WS_OVERLAPPEDWINDOW, 0, creation_dpi});
  const detail::window_rect default_rect =
      rect_to_window_rect(default_window_rect);
  std::optional<detail::window_rect> saved_rect;
  bool saved_maximized = false;
  if (options.state_file.has_value()) {
    const std::optional<detail::window_state> saved =
        load_window_state(*options.state_file);
    if (saved.has_value()) {
      saved_rect = detail::window_rect{saved->x, saved->y, saved->width,
                                       saved->height};
      saved_maximized = saved->maximized;
    }
  }
  const detail::initial_rect initial = detail::resolve_initial_rect(
      saved_rect, saved_maximized, enumerate_work_areas(), default_rect);
  HWND hwnd = CreateWindowExW(0, kClassName, title.c_str(),
                              WS_OVERLAPPEDWINDOW, initial.rect.x,
                              initial.rect.y, initial.rect.width,
                              initial.rect.height, nullptr, nullptr, module,
                              instance.get());
  if (hwnd == nullptr) {
    return qcore::result<std::unique_ptr<window>>::err(
        win32_error("CreateWindowExW failed", GetLastError()));
  }
  instance->handle_ = hwnd;
  instance->start_maximized_ = initial.maximized;
  instance->record_frame_snapshot();

  // Dark title bar (Windows 11, amendment 5). Best-effort: failure is
  // ignored — older Windows has no DWMWA_USE_IMMERSIVE_DARK_MODE.
  // (dwmapi is linked in engine/qcore-host/CMakeLists.txt; the value-20
  // guard lives at file scope above.)
  BOOL use_dark_mode = TRUE;
  const HRESULT dark_hr = DwmSetWindowAttribute(
      hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &use_dark_mode,
      sizeof(use_dark_mode));
  if (FAILED(dark_hr)) {
    log_window(qcore::logging::level::debug,
               "dark title bar not applied (DwmSetWindowAttribute failed)");
  }

  if (options.start_fullscreen) {
    auto fullscreen_result = instance->set_fullscreen(true);
    if (!fullscreen_result.has_value()) {
      static_cast<void>(DestroyWindow(hwnd));
      instance->handle_ = nullptr;
      return qcore::result<std::unique_ptr<window>>::err(fullscreen_result.error());
    }
  }

  log_window(qcore::logging::level::info,
             "window created (client " + std::to_string(options.width) +
                 "x" + std::to_string(options.height) + ", window " +
                 std::to_string(initial.rect.width) + "x" +
                 std::to_string(initial.rect.height) + " at (" +
                 std::to_string(initial.rect.x) + "," +
                 std::to_string(initial.rect.y) + "), " +
                 (saved_rect.has_value() ? "restored" : "centered") +
                 (initial.maximized ? " maximized" : "") + ", " +
                 std::to_string(creation_dpi) + " DPI)");
  return qcore::result<std::unique_ptr<window>>::ok(std::move(instance));
}

// ---------------------------------------------------------------------------
// Lifetime (move + destroy)
// ---------------------------------------------------------------------------

window::window(window&& other) noexcept
    : options_(std::move(other.options_)),
      handle_(other.handle_),
      fullscreen_(other.fullscreen_),
      start_maximized_(other.start_maximized_),
      close_requested_callback_(
          std::move(other.close_requested_callback_)),
      webview_resize_callback_(std::move(other.webview_resize_callback_)),
      webview_visibility_callback_(
          std::move(other.webview_visibility_callback_)),
      webview_focus_callback_(std::move(other.webview_focus_callback_)),
      timer_callback_(std::move(other.timer_callback_)),
      timer_id_callback_(std::move(other.timer_id_callback_)),
      app_message_callback_(std::move(other.app_message_callback_)),
      end_session_callback_(std::move(other.end_session_callback_)),
      fullscreen_placement_(other.fullscreen_placement_),
      has_saved_placement_(other.has_saved_placement_) {
  other.handle_ = nullptr;
  other.fullscreen_ = false;
  other.start_maximized_ = false;
  other.has_saved_placement_ = false;
  if (handle_ != nullptr) {
    // The HWND's GWLP_USERDATA pointed at `other`; re-point it at this
    // object, which now owns the HWND.
    repoint_userdata(to_hwnd(handle_), this);
  }
}

window& window::operator=(window&& other) noexcept {
  if (this == &other) {
    return *this;
  }
  if (handle_ != nullptr) {
    if (DestroyWindow(to_hwnd(handle_)) == 0) {
      // Move assignment is noexcept: the log itself must not throw
      // (run #30: bugprone-exception-escape).
      detail::log_best_effort_noexcept([] {
        log_window(qcore::logging::level::warning,
                   "DestroyWindow failed in move assignment (Win32 error " +
                       std::to_string(GetLastError()) + ")");
      });
    }
    handle_ = nullptr;
  }
  has_saved_placement_ = false;

  options_ = std::move(other.options_);
  handle_ = other.handle_;
  fullscreen_ = other.fullscreen_;
  start_maximized_ = other.start_maximized_;
  close_requested_callback_ = std::move(other.close_requested_callback_);
  webview_resize_callback_ = std::move(other.webview_resize_callback_);
  webview_visibility_callback_ =
      std::move(other.webview_visibility_callback_);
  webview_focus_callback_ = std::move(other.webview_focus_callback_);
  timer_callback_ = std::move(other.timer_callback_);
  timer_id_callback_ = std::move(other.timer_id_callback_);
  app_message_callback_ = std::move(other.app_message_callback_);
  end_session_callback_ = std::move(other.end_session_callback_);
  fullscreen_placement_ = other.fullscreen_placement_;
  has_saved_placement_ = other.has_saved_placement_;

  other.handle_ = nullptr;
  other.fullscreen_ = false;
  other.start_maximized_ = false;
  other.has_saved_placement_ = false;
  if (handle_ != nullptr) {
    repoint_userdata(to_hwnd(handle_), this);
  }
  return *this;
}

window::~window() {
  if (handle_ != nullptr) {
    const HWND hwnd = to_hwnd(handle_);
    // DestroyWindow sends WM_NCDESTROY synchronously, which clears the
    // GWLP_USERDATA pointer, so no WndProc call can touch this object
    // after this returns.
    if (DestroyWindow(hwnd) == 0) {
      // The destructor is implicitly noexcept: the log itself must not
      // throw (run #30: bugprone-exception-escape).
      detail::log_best_effort_noexcept([] {
        log_window(qcore::logging::level::warning,
                   "DestroyWindow failed in ~window (Win32 error " +
                       std::to_string(GetLastError()) + ")");
      });
    }
    handle_ = nullptr;
  }
  has_saved_placement_ = false;
}

// ---------------------------------------------------------------------------
// Visibility + message loop
// ---------------------------------------------------------------------------

void window::set_placeholder_text(std::wstring text) {
  placeholder_text_ = std::move(text);
  if (handle_ != nullptr) {
    InvalidateRect(static_cast<HWND>(handle_), nullptr, TRUE);
  }
}

const std::wstring& window::placeholder_text() const noexcept {
  return placeholder_text_;
}

void window::show() {
  if (handle_ == nullptr) {
    return;
  }
  // ShowWindow's return value reports the previous visibility, not
  // success or failure — there is nothing to check here.
  // Step 4: a restored maximized state shows maximized (the window was
  // created at its normal rect); first launch shows normally.
  static_cast<void>(ShowWindow(
      to_hwnd(handle_), start_maximized_ ? SW_SHOWMAXIMIZED : SW_SHOW));
}

void window::hide() {
  if (handle_ == nullptr) {
    return;
  }
  static_cast<void>(ShowWindow(to_hwnd(handle_), SW_HIDE));
}

int window::min_client_width() const { return options_.min_width; }

int window::min_client_height() const { return options_.min_height; }

// Step 4: saves the current window rect + maximized flag to
// options_.state_file, atomically (temp file + replace) and
// best-effort: any failure is logged and ignored — a failed save must
// never fail shutdown. The host calls this from request_shutdown()
// while the HWND is still valid, before any teardown; both close paths
// (WM_CLOSE -> close-requested callback, and the bridge's host.shutdown)
// funnel through request_shutdown(), so one call covers both. No-op
// when state_file is unset or the window has no native handle.
//
// Coordinate rule (Step 4, note 1): the saved rect is always in SCREEN
// coordinates. In the normal state GetWindowRect already returns screen
// coordinates; when maximized/minimized (or closing from fullscreen)
// the restored rect comes from WINDOWPLACEMENT::rcNormalPosition,
// which is in workspace coordinates and is converted with the
// (rcWork - rcMonitor) offset of the window's monitor — so a top or
// left taskbar never makes the window drift on restore.
// REG-191: only the thread that owns the window may ask it for its frame.
// GetWindowPlacement and GetWindowRect are synchronous messages into that
// thread, so a caller on another thread blocks with no timeout whenever the
// owner is not pumping — which is what happens when the host is shut down
// from a thread that owns no window (the supervisor test does exactly that,
// and any busy UI thread produces the same shape). The window thread records
// the frame whenever it changes and capture_state_to_save() reads that copy
// never sends the owning thread anything.
void window::record_frame_snapshot() noexcept {
  const HWND hwnd = to_hwnd(handle_);
  if (hwnd == nullptr) {
    return;
  }
  WINDOWPLACEMENT placement{};
  placement.length = sizeof(placement);
  if (GetWindowPlacement(hwnd, &placement) == 0) {
    return;  // Keep the last good snapshot; the next change records again.
  }
  RECT rect{};
  if (GetWindowRect(hwnd, &rect) == 0) {
    return;
  }
  frame_snapshot next;
  next.x = static_cast<std::int32_t>(rect.left);
  next.y = static_cast<std::int32_t>(rect.top);
  next.width = static_cast<std::int32_t>(rect.right - rect.left);
  next.height = static_cast<std::int32_t>(rect.bottom - rect.top);
  next.normal_left = static_cast<std::int32_t>(placement.rcNormalPosition.left);
  next.normal_top = static_cast<std::int32_t>(placement.rcNormalPosition.top);
  next.normal_right = static_cast<std::int32_t>(placement.rcNormalPosition.right);
  next.normal_bottom =
      static_cast<std::int32_t>(placement.rcNormalPosition.bottom);
  next.show_cmd = static_cast<std::int32_t>(placement.showCmd);
  next.valid = true;
  const std::lock_guard<std::mutex> lock(frame_mutex_);
  frame_ = next;
}

// REG-197: the save is split in two so its file work can be bounded.
//
// capture_state_to_save() runs on the window thread: it reads the REG-191
// frame snapshot and asks the window for its monitor only when the window is
// maximized or minimized (MonitorFromWindow/GetMonitorInfoW). Everything
// that can block on a filesystem (securing the directory, the temp file, the
// replace) is in write_state_file(), which touches no window and no member
// of this class, so host::perform_shutdown can run it on a helper thread and
// abandon it when the disk stalls. Bounding the whole save instead would put
// the monitor query back on a thread that does not own the window, which is
// exactly what REG-191 removed.
window::state_to_save window::capture_state_to_save() noexcept {
  try {
    if (handle_ == nullptr || !options_.state_file.has_value()) {
      return {};
    }
    const HWND hwnd = to_hwnd(handle_);
    detail::window_state state{0, 0, 0, 0, false};
    if (fullscreen_) {
      // Closing from fullscreen: the saved placement is the
      // pre-fullscreen rect (its rcNormalPosition is workspace
      // coordinates — convert with the monitor's offset).
      if (!has_saved_placement_) {
        detail::log_best_effort_noexcept([] {
          log_window(qcore::logging::level::warning,
                     "no saved placement while saving state from fullscreen; "
                     "window state not saved");
        });
        return {};
      }
      const std::optional<monitor_rects> monitor =
          monitor_rects_for_window(hwnd);
      if (!monitor.has_value()) {
        detail::log_best_effort_noexcept([] {
          log_window(
              qcore::logging::level::warning,
              "monitor not resolved while saving state from fullscreen; "
              "window state not saved");
        });
        return {};
      }
      const RECT normal_rect{static_cast<LONG>(fullscreen_placement_.normal_left),
                             static_cast<LONG>(fullscreen_placement_.normal_top),
                             static_cast<LONG>(fullscreen_placement_.normal_right),
                             static_cast<LONG>(fullscreen_placement_.normal_bottom)};
      const detail::window_rect screen =
          detail::placement_to_screen_rect(
              rect_to_window_rect(normal_rect), monitor->monitor,
              monitor->work);
      state = detail::window_state{
          screen.x, screen.y, screen.width, screen.height,
          fullscreen_placement_.show_cmd ==
              static_cast<std::int32_t>(SW_SHOWMAXIMIZED)};
    } else {
      // REG-191: the frame comes from the copy the window thread recorded.
      // Nothing on this path sends the owning thread a message, so teardown
      // cannot block on a window that is not pumping.
      frame_snapshot frame;
      {
        const std::lock_guard<std::mutex> lock(frame_mutex_);
        frame = frame_;
      }
      if (!frame.valid) {
        detail::log_best_effort_noexcept([] {
          log_window(qcore::logging::level::warning,
                     "window frame not recorded yet while saving state; "
                     "window state not saved and no state file was touched");
        });
        return {};
      }
      if (frame.show_cmd == SW_SHOWMAXIMIZED ||
          frame.show_cmd == SW_SHOWMINIMIZED ||
          frame.show_cmd == SW_SHOWMINNOACTIVE) {
        // Maximized or minimized: the normal rect is workspace
        // coordinates — convert with the monitor's offset. A minimized
        // window restores to its normal rect (maximized=false).
        const std::optional<monitor_rects> monitor =
            monitor_rects_for_window(hwnd);
        if (!monitor.has_value()) {
          detail::log_best_effort_noexcept([] {
            log_window(qcore::logging::level::warning,
                       "monitor not resolved while saving state; window "
                       "state not saved");
          });
          return {};
        }
        const RECT normal_rect{static_cast<LONG>(frame.normal_left),
                               static_cast<LONG>(frame.normal_top),
                               static_cast<LONG>(frame.normal_right),
                               static_cast<LONG>(frame.normal_bottom)};
        const detail::window_rect screen =
            detail::placement_to_screen_rect(
                rect_to_window_rect(normal_rect), monitor->monitor,
                monitor->work);
        state = detail::window_state{
            screen.x, screen.y, screen.width, screen.height,
            frame.show_cmd == static_cast<std::int32_t>(SW_SHOWMAXIMIZED)};
      } else {
        // Normal state: the recorded rect is already in screen
        // coordinates — use it directly.
        const detail::window_rect screen{frame.x, frame.y, frame.width,
                                         frame.height};
        state = detail::window_state{screen.x, screen.y, screen.width,
                                     screen.height, false};
      }
    }
    return state_to_save{state.x, state.y, state.width, state.height,
                         state.maximized, true};
  } catch (...) {
    detail::log_best_effort_noexcept([] {
      log_window(qcore::logging::level::warning,
                 "window state capture threw; window state not saved");
    });
    return {};
  }
}

// REG-197: the write, as a free function of its arguments. It logs nothing on
// either path: it may run on a helper thread that the caller abandons when the
// bound expires, and a detached thread calling into a logger the teardown has
// already flushed is a use-after-free. The outcome goes back by value and the
// caller logs it.
window::state_write_result write_window_state_file(
    const std::filesystem::path& state_file,
    window::state_to_save state) noexcept {
  // The outcome types are nested in window; at namespace scope they are
  // reachable only through it. These aliases keep the body reading the same
  // way it would inside the class.
  using state_write_outcome = window::state_write_outcome;
  using state_write_result = window::state_write_result;
  if (state_file.empty() || !state.valid) {
    return state_write_result{state_write_outcome::nothing_to_write, 0};
  }
  try {
    const detail::window_state to_write{state.x, state.y, state.width,
                                        state.height, state.maximized};
    // Atomic best-effort write (Step 4, note 3): temp file + replace, so a
    // crash mid-write can never corrupt the last good state.
    // REG-198: this function does not create or secure the parent directory.
    // It runs on the teardown path under a deadline, and securing a directory
    // walks everything under it (secure_data_directory ends in a recursive
    // DACL rewrite), which is where the teardown watchdog fired. Even an
    // exists-then-secure guard is not safe here: the directory can appear
    // between the check and the call, and the walk then runs at shutdown on
    // a directory this code did not create. host::create() makes and secures
    // the directory at start, so a missing parent here means that did not
    // happen, and the save is skipped with an accurate outcome.
    const detail::state_directory_result directory =
        detail::classify_state_directory(state_file.parent_path());
    switch (directory.status) {
      case detail::state_directory_status::present:
        break;
      case detail::state_directory_status::missing:
        return state_write_result{state_write_outcome::directory_missing, 0};
      case detail::state_directory_status::not_a_directory:
        return state_write_result{
            state_write_outcome::directory_not_a_directory, 0};
      case detail::state_directory_status::reparse_point:
        return state_write_result{
            state_write_outcome::directory_reparse_point, 0};
      case detail::state_directory_status::query_failed:
        return state_write_result{state_write_outcome::directory_query_failed,
                                  directory.code};
    }
    std::filesystem::path tmp_file = state_file;
    tmp_file += ".tmp";
    {
      std::ofstream out(tmp_file, std::ios::binary | std::ios::trunc);
      if (!out) {
        return state_write_result{state_write_outcome::temp_open_failed, 0};
      }
      out << detail::serialize_window_state(to_write);
      out.flush();
      if (!out) {
        std::error_code remove_error;
        std::filesystem::remove(tmp_file, remove_error);
        return state_write_result{state_write_outcome::temp_write_failed, 0};
      }
    }
    if (MoveFileExW(tmp_file.c_str(), state_file.c_str(),
                    MOVEFILE_REPLACE_EXISTING) == 0) {
      const DWORD code = GetLastError();
      std::error_code remove_error;
      std::filesystem::remove(tmp_file, remove_error);
      return state_write_result{state_write_outcome::replace_failed,
                                static_cast<int>(code)};
    }
    return state_write_result{state_write_outcome::written, 0};
  } catch (...) {
    // noexcept boundary: the save must never throw into shutdown. The outcome
    // says an exception was thrown, not which one, and specifically does not
    // claim temp_write_failed: this record's job is to say why, and a
    // mislabelled why is worse than a vague one.
    return state_write_result{state_write_outcome::write_threw, 0};
  }
}

int window::run_message_loop() {
  MSG msg{};
  while (true) {
    const BOOL result = GetMessageW(&msg, nullptr, 0, 0);
    if (result == 0) {
      break;  // WM_QUIT — wParam carries the process exit code.
    }
    if (result == -1) {
      log_window(qcore::logging::level::error,
                 "GetMessageW failed (Win32 error " +
                     std::to_string(GetLastError()) + ")");
      // A message-loop failure is a startup failure (the loop is the
      // application's run path); the named exit code, never a literal.
      return kExitStartupFailure;
    }
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return static_cast<int>(msg.wParam);
}

// ---------------------------------------------------------------------------
// Fullscreen
// ---------------------------------------------------------------------------

qcore::result<void> window::set_fullscreen(bool fullscreen) {
  if (fullscreen == fullscreen_) {
    return qcore::result<void>::ok();  // Idempotent no-op.
  }
  if (handle_ == nullptr) {
    return qcore::result<void>::err(make_window_error(
        qcore::errors::kInvalidArgument,
        "set_fullscreen called on a window with no native handle"));
  }
  const HWND hwnd = to_hwnd(handle_);

  if (fullscreen) {
    // Save the current placement first — it is restored on exit.
    // Stack value + mirror (PR D): no heap allocation, so the old
    // out-of-memory path is gone with the allocation.
    WINDOWPLACEMENT current{};
    current.length = sizeof(current);
    if (GetWindowPlacement(hwnd, &current) == 0) {
      const DWORD code = GetLastError();
      return qcore::result<void>::err(
          win32_error("GetWindowPlacement failed", code));
    }
    const saved_placement saved = to_saved_placement(current);
    const HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (monitor == nullptr) {
      return qcore::result<void>::err(make_window_error(
          qcore::errors::kInternal, "MonitorFromWindow returned null"));
    }
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(monitor, &info) == 0) {
      const DWORD code = GetLastError();
      return qcore::result<void>::err(
          win32_error("GetMonitorInfoW failed", code));
    }

    // Borderless: drop the overlapped frame, then cover the monitor.
    // Preserve WS_VISIBLE so an already-visible window does not flicker/hide
    // and a hidden window stays hidden (the host alone decides when it shows).
    const LONG_PTR visible_bit =
        GetWindowLongPtrW(hwnd, GWL_STYLE) & static_cast<LONG_PTR>(WS_VISIBLE);
    SetLastError(0);
    if (SetWindowLongPtrW(hwnd, GWL_STYLE,
                          static_cast<LONG_PTR>(WS_POPUP) | visible_bit) == 0) {
      const DWORD code = GetLastError();
      if (code != 0) {
        return qcore::result<void>::err(
            win32_error("SetWindowLongPtrW failed entering fullscreen",
                        code));
      }
    }
    const RECT& monitor_rect = info.rcMonitor;
    if (SetWindowPos(hwnd, HWND_TOP, monitor_rect.left, monitor_rect.top,
                     monitor_rect.right - monitor_rect.left,
                     monitor_rect.bottom - monitor_rect.top,
                     SWP_FRAMECHANGED | SWP_NOACTIVATE) == 0) {
      const DWORD code = GetLastError();
      // Best-effort rollback: restore the overlapped style and placement.
      const WINDOWPLACEMENT rollback = to_window_placement(saved);
      static_cast<void>(SetWindowLongPtrW(
          hwnd, GWL_STYLE,
          static_cast<LONG_PTR>(WS_OVERLAPPEDWINDOW) | visible_bit));
      static_cast<void>(SetWindowPlacement(hwnd, &rollback));
      static_cast<void>(SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                                         SWP_FRAMECHANGED | SWP_NOACTIVATE));
      return qcore::result<void>::err(
          win32_error("SetWindowPos failed entering fullscreen", code));
    }

    fullscreen_placement_ = saved;
    has_saved_placement_ = true;
    fullscreen_ = true;
    log_window(qcore::logging::level::info, "entered fullscreen");
    return qcore::result<void>::ok();
  }

  // Leaving fullscreen: restore the overlapped style (preserving WS_VISIBLE),
  // then the saved placement (size, position, and maximized/minimized state).
  const LONG_PTR visible_bit =
      GetWindowLongPtrW(hwnd, GWL_STYLE) & static_cast<LONG_PTR>(WS_VISIBLE);
  SetLastError(0);
  if (SetWindowLongPtrW(
          hwnd, GWL_STYLE,
          static_cast<LONG_PTR>(WS_OVERLAPPEDWINDOW) | visible_bit) == 0) {
    const DWORD code = GetLastError();
    if (code != 0) {
      return qcore::result<void>::err(win32_error(
          "SetWindowLongPtrW failed leaving fullscreen", code));
    }
  }
  if (!has_saved_placement_) {
    // Should not happen — entering fullscreen always saves a placement.
    // Fall back to a frame refresh; the window keeps its current rect.
    log_window(qcore::logging::level::warning,
               "no saved placement when leaving fullscreen");
    if (SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                         SWP_FRAMECHANGED | SWP_NOACTIVATE) == 0) {
      log_window(qcore::logging::level::warning,
                 "SetWindowPos failed leaving fullscreen (Win32 error " +
                     std::to_string(GetLastError()) + ")");
    }
    fullscreen_ = false;
    return qcore::result<void>::ok();
  }
  const WINDOWPLACEMENT restore = to_window_placement(fullscreen_placement_);
  if (SetWindowPlacement(hwnd, &restore) == 0) {
    const DWORD code = GetLastError();
    // The style is already restored; the saved placement is kept so a
    // retry of set_fullscreen(false) can still restore the rect.
    return qcore::result<void>::err(
        win32_error("SetWindowPlacement failed leaving fullscreen", code));
  }
  if (SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED |
                       SWP_NOACTIVATE) == 0) {
    log_window(qcore::logging::level::warning,
               "SetWindowPos failed leaving fullscreen (Win32 error " +
                   std::to_string(GetLastError()) + ")");
  }
  has_saved_placement_ = false;
  fullscreen_ = false;
  log_window(qcore::logging::level::info, "left fullscreen");
  return qcore::result<void>::ok();
}

bool window::is_fullscreen() const { return fullscreen_; }

std::uint32_t window::dpi() const {
  if (handle_ == nullptr) {
    return 96;  // 100% scaling fallback; no HWND yet.
  }
  return GetDpiForWindow(to_hwnd(handle_));
}

void* window::native_handle() const { return handle_; }

// ---------------------------------------------------------------------------
// WebView wiring + callbacks
// ---------------------------------------------------------------------------

qcore::result<void> window::resize_webview(int x, int y, int width,
                                           int height) {
  if (!webview_resize_callback_) {
    return qcore::result<void>::ok();  // No-op when the host has not wired it.
  }
  webview_resize_callback_(x, y, width, height);
  return qcore::result<void>::ok();
}

void window::set_close_requested_callback(std::function<void()> callback) {
  close_requested_callback_ = std::move(callback);
}

void window::set_webview_resize_callback(
    std::function<void(int x, int y, int width, int height)> callback) {
  webview_resize_callback_ = std::move(callback);
}

void window::set_webview_visibility_callback(
    std::function<void(bool visible)> callback) {
  webview_visibility_callback_ = std::move(callback);
}

void window::set_webview_focus_callback(std::function<void()> callback) {
  webview_focus_callback_ = std::move(callback);
}

void window::set_timer_callback(std::function<void()> callback) {
  timer_callback_ = std::move(callback);
}

void window::set_timer_id_callback(
    std::function<void(std::uintptr_t timer_id)> callback) {
  timer_id_callback_ = std::move(callback);
}

void window::set_app_message_callback(
    std::function<void(std::uint32_t id)> callback) {
  app_message_callback_ = std::move(callback);
}

void window::post_app_message(std::uint32_t id) {
  if (handle_ == nullptr) {
    return;
  }
  // Best-effort: a failed post leaves the queued work for the
  // next post (the host re-posts on every new degradation).
  ::PostMessageW(static_cast<HWND>(handle_), WM_APP + id, 0, 0);
}

void window::set_end_session_callback(std::function<void()> callback) {
  end_session_callback_ = std::move(callback);
}

// Callback dispatch for the window procedure (see the header comment).
// The procedure has already done the Win32 work for the message
// (WM_DPICHANGED: SetWindowPos to the suggested rect); this only maps the
// message to the stored callback. Every callback is guarded: an empty
// std::function is never invoked.
void window::handle_window_message(window_message msg) {
  switch (msg.message) {
    case WM_DPICHANGED: {
      // The window was already moved/resized to the suggested rect;
      // rescale the WebView bounds to the new client rect.
      resize_webview_to_client_rect(*this);
      break;
    }
    case WM_SIZE: {
      if (msg.w_param == SIZE_MINIMIZED) {
        if (webview_visibility_callback_) {
          webview_visibility_callback_(false);
        }
      } else {
        if (webview_visibility_callback_) {
          webview_visibility_callback_(true);
        }
        resize_webview_to_client_rect(*this);
      }
      break;
    }
    case WM_SETFOCUS: {
      if (webview_focus_callback_) {
        webview_focus_callback_();
      }
      break;
    }
    case WM_TIMER: {
      if (timer_id_callback_) {
        timer_id_callback_(static_cast<std::uintptr_t>(msg.w_param));
      } else if (timer_callback_) {
        timer_callback_();
      }
      break;
    }
    case WM_ENDSESSION: {
      // Wave 3, item 7b: wParam TRUE means the session really is ending
      // — run the end-session callback (the host closes the WebView2
      // controller synchronously and flushes the logs). wParam FALSE
      // means the session end was cancelled after WM_QUERYENDSESSION:
      // nothing is cleaned up and the app keeps running.
      if (msg.w_param != 0) {
        if (end_session_callback_) {
          end_session_callback_();
        }
      } else {
        log_window(qcore::logging::level::info,
                   "WM_ENDSESSION with wParam FALSE: session end "
                   "cancelled; continuing");
      }
      break;
    }
    case WM_CLOSE: {
      if (close_requested_callback_) {
        close_requested_callback_();
      }
      break;
    }
    default: {
      // App-defined messages (WM_APP + id): dispatched here so
      // the host's degradation delivery runs in the message loop
      // proper, never inside the timer callback above.
      if (msg.message >= WM_APP && msg.message < WM_APP + 0x100U &&
          app_message_callback_) {
        app_message_callback_(
            static_cast<std::uint32_t>(msg.message - WM_APP));
      }
      break;
    }
  }
}

}  // namespace qcore::host
