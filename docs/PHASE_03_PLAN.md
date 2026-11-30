# Phase 03 — Native Windows Application Host — Architecture Plan

**Status: APPROVED 2026-11-29 ~20:04 EET; IMPLEMENTED — Phase 03 closed 2026-11-30 (CI run #34 green, 6/6). This plan is now the as-built record: the stale sections were corrected at close (see §0.2).**
**Author: Muse (قاسم) — 2026-11-29.**
**Basis: Phase 02 formally closed on tag `phase-02-complete` (`ce6da34`, run #20 green, 6/6 jobs).**

## 0. Directive decisions (from the user, 2026-11-29 ~19:53 EET)

1. **Phase 03 builds the first real, runnable, native Windows application from scratch** on top of the Phase 02 libraries (`qcore-base`, `qcore-logging` including `memory_monitor`, `qcore-diagnostics`).
2. **No code is ported or reused from any previous project** — the host and its UI are written from scratch, to guarantee full compatibility.
3. The host is the **unified base for every later system application**. The remaining `Platform / Memory / Concurrency` layers of `MASTER SPEC V2.1` are **deferred** until this host proves stable.
4. **No `src/` code is written before the user explicitly approves this plan.**

## 0.1 Approval + amendments (user, 2026-11-29 ~20:04 EET)

- **Plan approved officially**, with Q1–Q6 answered as proposed (§10 — all marked *Approved*).
- **Five amendments (frozen into this plan before implementation):**
  1. Protocol table (§6.3) gains `host.reload_ui` and `host.set_fullscreen` (see §6.3).
  2. CI step (§11.5) uploads ready-to-run artifacts for **Release and Debug** (`qassimz-host.exe` + `WebView2Loader.dll` + `ui/` each) for the §9.2 operational tests.
  3. The app is a real GUI app: **Windows GUI Subsystem (`WIN32`)** — no console window — and the `ui/` folder path resolves from the **executable path** (`GetModuleFileNameW`), never from the current working directory.
  4. Security: **`AreHostObjectsAllowed = false`** added explicitly (§7, rule 16); the host is wrapped in a **`host` class** instead of the global `request_shutdown()` function (§5.8) — no global state, easier testing, clang-tidy-friendly.
  5. Windows 11 touches without flashing: **Zero White Flash** (dark window background + WebView2 `DefaultBackgroundColor` dark + show the window after the first paint) and a **dark title bar** via `DWMWA_USE_IMMERSIVE_DARK_MODE` (best-effort, `dwmapi`, Windows only).

## 0.2 Corrections at close (2026-11-30, Phase 03 close — run #34 green)

Three sections of this plan were stale against the as-built code and are corrected in place below:

1. **§3 — the `.rc` never embedded the manifest.** The plan said `qassimz-host.rc` embeds the manifest (`CREATEPROCESS_MANIFEST_RESOURCE_ID`, `RT_MANIFEST`). Reality (run #22): embedding it there produced a duplicate `MANIFEST` resource (`CVT1100` / `LNK1123`) — the manifest is a CMake source, passed via `/MANIFESTINPUT`, and the `.rc` is version-info only. The §3 tree now says so, and also lists the real `ui/` files (`app.css`, `fallback.js`), the real `detail/` headers, and the three test files added after this plan was written (`test_host_identity.cpp`, `test_host_utf8.cpp`, `test_host_window_geometry.cpp`). The runbook `PHASE_03_OPERATIONAL_TESTS.md` was never written as a separate file — the operational checks stayed in the CI runs and the user's PC tests (see the Phase 03 report).
2. **§5.1 — `window` factory + options.** The sketch showed `static qcore::result<window> create(...)`. Reality (hardening, Wave 1): factories return `result<std::unique_ptr<T>>`. The sketch now shows the real factory, the real `window_options` defaults (neutral title `"Host"`, min client 960×600, `state_file`, `icon_resource_id`), and the Step 4 members (`save_state()`, `min_client_width()`/`min_client_height()`).
3. **§5.8 — `host` factory + options.** The sketch showed `static qcore::result<host> create(...)` and defaulted move operations. Reality (hardening, Wave 1): the factory returns `result<std::unique_ptr<host>>` and the move operations are **deleted** (a wired host must never move — its callbacks capture `this`). The sketch now shows the real factory, the deleted moves, the **required** `app_id` in `host_options`, and the app-layer extension points (`register_handler`, `emit_event`).

## 1. Goal and non-goals

### 1.1 What Phase 03 must prove

A single native Windows executable that:

- opens a real Win32 window, resizes, goes fullscreen, survives DPI changes, and shuts down safely;
- loads a local web UI through WebView2 from **restricted, verified local assets only**;
- talks to that UI through a **versioned, validated, structured message protocol** (C++ ↔ JS bridge);
- **detects a renderer crash and recovers the UI safely without the application crashing**;
- enforces **strict WebView2 security rules** (navigation/assets restriction, unneeded permissions disabled, isolated user-data folder, strict validation of every JS message);
- reports its own health through `qcore-logging` + `qcore-diagnostics` + `qcore::current_process_memory()`.

### 1.2 What Phase 03 explicitly does NOT do

- No porting of any existing application (Hub / Fonts / Thumbs / Studio / any other project).
- No remote content: no CDN, no external fonts/scripts, no network fetch by the UI.
- No installer, no auto-update, no packaging (the deliverable is the `.exe` + its UI folder + `WebView2Loader.dll` next to it).
- No multi-window, no tabs, no system tray, no native menus/toolbars.
- No product UI: the Phase 03 UI is a **proof UI only** (status, bridge tests, memory readout, recovery banner). Real product UIs are layered on top later.
- No `Platform / Memory / Concurrency` layers from the Master Spec — deferred by directive.

## 2. Architecture overview

```
apps/qassimz-host/            thin executable: main() only
  └─ engine/qcore-host/       the reusable host library (the unified base)
       ├─ window             Win32 window + lifecycle
       ├─ lifecycle          lifecycle state machine (pure logic)
       ├─ bridge             structured messaging protocol (pure logic)
       ├─ security           WebView2 security policy (pure logic)
       ├─ webview            WebView2 adapter behind an interface (COM lives here only)
       ├─ recovery           recovery state machine (pure logic)
       └─ diagnostics        memory sampling + diagnostics bridge messages
  └─ Phase 02 libraries
       ├─ qcore-base         qcore::result<T,E>, qcore::error
       ├─ qcore-logging      logger, current_process_memory()
       └─ qcore-diagnostics  install_crash_handler() (WER backend)
  └─ Windows platform
       ├─ Win32 (window, message loop, DPI, fullscreen)
       ├─ WebView2 Runtime (Evergreen, on the machine — Win11 preinstalls it)
       └─ WebView2Loader (from the SDK, shipped next to the .exe)
```

### 2.1 The isolation rule (hard gate)

- **No `<windows.h>`, `<WebView2.h>`, or `<wil/...>` in any public header** (`engine/qcore-host/include/qcore/host/*`). Public headers are pure C++20 + `qcore` types only.
- All Win32 / COM / WebView2 code lives in `engine/qcore-host/src/` and `engine/qcore-host/src/detail/` (a private `detail/webview2_include.hpp` wrapper that sets `NOMINMAX` / `WIN32_LEAN_AND_MEAN` and includes the SDK headers).
- The WebView2 adapter is behind a pure-C++ interface (`qcore::host::webview`), so the lifecycle / bridge / security / recovery logic is testable **headless in CI with a fake** — no real WebView2 is ever instantiated in CI.
- Enforcement: a CI grep step fails the build if any public header includes a Windows/WebView2/WIL header, and the static-analysis job (MSVC `/analyze` + clang-tidy 22.1.8, `-k 0`) covers the host sources.

### 2.2 Threading and COM model

- **One UI thread, STA.** `CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)` at startup, `CoUninitialize()` at the very end. Every WebView2 call happens on the UI thread.
- WIL is used for **RAII COM pointers only** (`wil::com_ptr`, `wil::unique_cotaskmem_string`). Its throwing helpers are **not** used: every `HRESULT` is converted to `qcore::error` at the adapter boundary by a detail helper (`hresult_to_error`), and the host follows the project-wide convention — `qcore::result<T, E>`, no exceptions across module boundaries.
- The Win32 message loop is the only loop. WebView2 events arrive as COM callbacks on the UI thread; the bridge dispatches them synchronously into the protocol validator. A `WM_TIMER` (5 s) drives memory sampling.

## 3. Folder and module structure (proposed)

```
engine/qcore-host/
  CMakeLists.txt
  include/qcore/host/
    window.hpp          Win32 window wrapper (create/show/resize/fullscreen/DPI)
    lifecycle.hpp       lifecycle state machine (pure logic)
    bridge.hpp          structured messaging: envelope, validation, dispatcher
    security.hpp        security policy + pure allow/deny predicates
    webview.hpp         IWebView interface + webview_options (pure C++)
    recovery.hpp        recovery state machine (pure logic)
    diagnostics.hpp     memory sampling + diagnostics snapshot type
    host.hpp            host facade: host_options, host::run(), host::shutdown()
  src/
    window.cpp          Win32 implementation (RegisterClassEx, WndProc, WM_SIZE,
                        WM_DPICHANGED, WM_CLOSE, fullscreen toggle)
    lifecycle.cpp
    bridge.cpp
    security.cpp
    webview.cpp         adapter: CreateCoreWebView2Environment, controller,
                        navigation/message/process-failed handlers
    recovery.cpp
    diagnostics.cpp
    host.cpp            wiring: diagnostics install → window → webview → loop
    detail/
      webview2_include.hpp   the ONLY place that includes <windows.h>/<WebView2.h>/<wil/...>
      com_helpers.hpp        hresult_to_error(), wil::com_ptr helpers
      log_best_effort.hpp    log_best_effort_noexcept() (run #30: no exception escape)
      utf8.hpp               one strict UTF-8 <-> UTF-16 codec (Wave 3, item 5)
      window_geometry.hpp    pure window-rect math (Step 4, header-only)
      window_state.hpp       strict window-state JSON parse/serialize (Step 4)
  tests/
    test_host_bridge.cpp       protocol validation (see §7.1)
    test_host_security.cpp     navigation/origin/permission policy
    test_host_lifecycle.cpp    lifecycle state machine
    test_host_recovery.cpp     recovery state machine
    test_host_webview_fake.cpp fake IWebView + dispatcher correlation/timeout
    test_host_diagnostics.cpp  current_process_memory() sanity (real call, cheap)
    test_host_identity.cpp     app identity: app_id, title, user-data folder
    test_host_utf8.cpp         UTF-8 codec incl. Arabic paths (Wave 3, item 5)
    test_host_window_geometry.cpp  window rects + state save/restore (Step 4)

apps/qassimz-host/
  CMakeLists.txt      # add_executable(qassimz-host WIN32 ...) — GUI subsystem, no console
  src/main.cpp          thin: parse no args → install diagnostics → build host_options
                        → host::run() → return process exit code
  qassimz-host.manifest application manifest: Per-Monitor V2 DPI awareness
                        (a CMake source — CMake passes it via /MANIFESTINPUT)
  qassimz-host.rc       version info ONLY (FILEVERSION/PRODUCTVERSION 0,2,0,0);
                        must NOT embed the manifest (run #22: duplicate MANIFEST
                        resource CVT1100 / LNK1123 when embedded here too)
  ui/
    index.html          proof UI (from scratch, no framework, no CDN)
    app.css             shared styles
    app.js              bridge client: postMessage, correlation, recovery banner
    fallback.html       safe fallback page (recovery exhaustion, §6.4)
    fallback.js         fallback page client (posts host.reload_ui)

docs/
  PHASE_03_PLAN.md            this plan
  PHASE_03_OPERATIONAL_TESTS.md   (never written as a separate file — the
                        operational checks stayed in the CI runs + the user's
                        PC tests; see the Phase 03 report §9)
  PHASE_03_FOUNDATION_AND_HOST.md (written at close: the Phase 03 report)
```

### 3.1 Linkage to Phase 02

| Host part | Phase 02 dependency | How it is used |
|---|---|---|
| Every fallible operation (window creation, environment creation, controller creation, navigation, message dispatch) | `qcore::result<T, E>` / `qcore::error` (`qcore/result.hpp`, `qcore/error.hpp`) | All public host functions return `result`; no error is ever thrown across a module boundary. |
| Lifecycle events, bridge messages, failures | `qcore::logger` (`qcore/logging.hpp`, levels trace…fatal) | Structured logs with source tags `host.window`, `host.webview`, `host.bridge`, `host.recovery`. Message logs carry **type + id + size only — never payload contents**. |
| Process health | `qcore::current_process_memory()` → `qcore::result<memory_snapshot>` (`qcore/memory_monitor.hpp`: `working_set_bytes`, `private_bytes`, `peak_working_set_bytes`) | Sampled every 5 s on a `WM_TIMER`; warning logged above a threshold (proposed: 512 MiB working set, configurable in `host_options`); exposed to the UI via `host.get_memory`. |
| Process crash capture | `qcore::install_crash_handler(crash_handler_options)` (`qcore/diagnostics.hpp`, WER backend) | Installed once in `main()` before anything else, with the app dump directory + version. Renderer crashes are **not** process crashes (WebView2 is out-of-process) — they go through the recovery machine (§6), not the crash handler. |

## 4. SDK pinning — WebView2 + WIL (verified, no baseline change)

All facts below were verified against the pinned vcpkg baseline `ba33ef1a2fb3c6519e819cd767bb8fd1677f1323` and the public NuGet index on 2026-11-29.

### 4.1 The mechanism: vcpkg port `webview2` (already at the baseline)

- The port **`webview2` version `1.0.4370.26`** exists at the baseline (newest entry in `versions/w-/webview2.json`; port-version 0). It downloads the NuGet package `Microsoft.Web.WebView2 1.0.4370.26` from `https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/1.0.4370.26` with **SHA-512** `eb2faf9a00433ffd5879266242df494528f7c397df7622ffbaefd2c08437852832bea727446ba784ebf01861b958eac3a75e741ba30ff098d11bc02d5b9159e7` (pinned inside the portfile — vcpkg verifies it at install time).
- The port **depends on `wil`** (pulled automatically; WIL at the baseline is `1.0.260126.7`, header-only, MIT).
- **Change required: one line in `vcpkg.json`** — add `"webview2"` to `dependencies` (next to `"gtest"`). **The `builtin-baseline` does not change. No new baseline, no new registry, no CI break.**
- CMake: `find_package(unofficial-webview2 CONFIG REQUIRED)` → link `unofficial::webview2::webview2` (target defined by the port's `unofficial-webview2-config.cmake`).
- **Linkage: dynamic (project default triplet `x64-windows`).** The port then installs `WebView2Loader.dll` + `WebView2Loader.dll.lib` (and the WinRT `Microsoft.Web.WebView2.Core.winmd`). The `.exe` links the import lib; **`WebView2Loader.dll` is copied next to the `.exe` by a CMake post-build copy** from the vcpkg installed `bin/` directory. The deployment unit is the exe folder: `qassimz-host.exe` + `WebView2Loader.dll` + `ui/`.
- The SDK `1.0.4370.26` pairs with the Evergreen runtime branch `4370` (the GitHub runner image carries Edge `158.0.4370.33` — same branch).

### 4.2 The WebView2 Runtime (on the machine, not in the repo)

- The app needs the **Evergreen WebView2 Runtime** installed on the machine. **Windows 11 preinstalls it** — the operational tests run on the user's Windows 11 Pro, so this is satisfied there.
- **The GitHub-hosted `windows-latest` (Server 2025) image does NOT list a WebView2 Runtime** in its published software report (Edge + Edge Driver are listed; no WebView2 entry — verified 2026-11-29). **The plan therefore never assumes the runner has a runtime:**
  - Headless CI tests never instantiate a real WebView2 (fake adapter, §2.1) — they do not need a runtime at all.
  - The `.exe` **build** needs only the SDK (vcpkg provides it) — no runtime needed.
  - CI gains an **informational probe step** (registry check for the runtime client key) that reports the runner's state without failing the run — so the team learns the truth instead of assuming it.
  - At **app startup**, if the runtime is missing, `CreateCoreWebView2Environment` fails with a known `HRESULT`; the host converts it to a clear `qcore::error` ("WebView2 Runtime not found"), logs it, shows a plain Win32 message box with the fix, and exits with a **distinct exit code (proposed: 3)** — never a crash, never a silent failure.

## 5. Public contracts (`include/qcore/host/`) — proposed

All signatures use `qcore::result<T, E>` with `E = qcore::error`. No Windows types appear in any of these headers.

### 5.1 `window.hpp` — Win32 window wrapper

```cpp
// As built (corrected at close — the original sketch showed a
// result<window> factory and no Step 4 members; see §0.2).
struct window_options {
  std::string title = "Host";   // neutral default; the app sets its own
  int width = 1280;             // desired CLIENT size (DIPs)
  int height = 800;
  bool start_fullscreen = false;
  int min_width = 960;          // min CLIENT size (Step 4, DPI-aware)
  int min_height = 600;
  std::optional<std::filesystem::path> state_file;  // Step 4 save/restore
  std::optional<std::uint16_t> icon_resource_id;    // Step 4, unset = default
};

class window {
 public:
  // Hardening (Wave 1): factories return result<std::unique_ptr<T>>.
  static qcore::result<std::unique_ptr<window>> create(
      const window_options& options);
  void show();
  void hide();
  void save_state() noexcept;   // Step 4: atomic write to state_file
  int min_client_width() const;   // Step 4: WM_GETMINMAXINFO reads these
  int min_client_height() const;
  qcore::result<void> set_fullscreen(bool fullscreen);   // borderless fullscreen
  bool is_fullscreen() const;
  std::uint32_t dpi() const;                             // GetDpiForWindow
  void* native_handle() const;                           // HWND, opaque on purpose
  qcore::result<void> resize_webview(int x, int y, int width, int height);
  void set_close_requested_callback(std::function<void()> callback);
  // + resize/visibility/focus/timer/end-session callbacks (see window.hpp).
  // Runs the Win32 message loop until WM_QUIT. Returns the process exit code.
  int run_message_loop();
};
```

- Fullscreen: `WS_OVERLAPPEDWINDOW` → `WS_POPUP`, window placed over the monitor rect (`MonitorFromWindow` + `GetMonitorInfo`); previous placement saved and restored on exit from fullscreen.
- DPI: the application manifest declares **Per-Monitor V2** (see `apps/qassimz-host/qassimz-host.manifest`); `WM_DPICHANGED` repositions/resizes the window to the suggested rect and rescales the WebView bounds. No runtime `SetProcessDpiAwarenessContext` call — the manifest is the single source of truth.
- `WM_CLOSE` does **not** destroy the window directly: it calls the close-requested callback, which starts the safe-shutdown sequence (§6.4); the window is destroyed only after the WebView2 controller is closed.
- **Zero White Flash (amendment 5):** the window class background is a **dark brush** (proposed `#1D1D1D` — the QASSIMZ dark gray 50 from the design constitution, matching the UI); the WebView2 `DefaultBackgroundColor` is set to the same dark color (see §5.5); and the window is created **hidden** and shown only after the first paint is ready (first `NavigationCompleted` for the initial navigation — if that navigation fails, the window is shown with the fallback page instead, so it never stays hidden).
- **Dark title bar (amendment 5):** `DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &TRUE, sizeof(BOOL))` in `window.cpp`, **best-effort** (failure ignored — older Windows, no `dwmapi`). The host links `dwmapi` on Windows only. The `DWMWA_USE_IMMERSIVE_DARK_MODE` value is `20`; guard with `#ifndef` in case an older SDK header lacks it.

### 5.2 `lifecycle.hpp` — lifecycle state machine (pure logic, headless-testable)

```cpp
enum class lifecycle_state { created, starting, running, shutting_down, stopped, failed };

class lifecycle {
 public:
  lifecycle_state state() const;
  // Returns err() on an illegal transition (the transition table is the contract).
  qcore::result<void> transition(lifecycle_state next);
};
```

Transition table (the only legal moves):

| From | To | Trigger |
|---|---|---|
| `created` | `starting` | `host::run()` begins |
| `starting` | `running` | window + environment + controller + UI all ready |
| `starting` | `failed` | any startup step returns `err()` |
| `running` | `shutting_down` | close requested (window, Alt+F4, `host.shutdown` message) |
| `shutting_down` | `stopped` | controller closed, environment released, loop quit |
| `shutting_down` | `failed` | teardown step fails (logged, exit code preserved) |
| `failed` | `stopped` | terminal cleanup |

### 5.3 `bridge.hpp` — structured messaging (pure logic, headless-testable)

```cpp
struct message_envelope { std::uint32_t version; std::string id; std::string type; /* payload: parsed JSON object */ };
struct message_error { std::string code; std::string message; };

class bridge {
 public:
  using handler = std::function<qcore::result</*json*/>(const /*json*/& payload)>;
  qcore::result<void> register_handler(std::string type, handler fn);  // exact-match types only
  qcore::result<std::string> handle_incoming(const std::string& raw);   // validate → dispatch → response JSON
  std::string make_event(const std::string& type, const /*json*/& payload);  // C++ → JS, one-way
};
```

- The JSON value type is the host's own minimal JSON value (built from scratch in `bridge.cpp` — **no new JSON dependency**; the protocol needs objects/strings/numbers/booleans/null only). The parser is strict: duplicate keys rejected, trailing data rejected, depth cap 32, nesting cap enforced.
- Request/response correlation: the JS side generates `id`s; the C++ side echoes the same `id` in the response. Pending requests on the JS side time out after 5 s (client-side rule, `ui/app.js`).
- Handler failures return a structured `error` object — they never throw and never crash the host.

### 5.4 `security.hpp` — security policy (pure logic, headless-testable)

```cpp
struct security_policy {
  std::string allowed_host = "app.qassimz.local";   // the ONLY host the UI may use
  std::string user_data_folder;                      // isolated, per-app (see §7)
  bool devtools_enabled = false;                     // true in Debug builds only
};

bool is_navigation_allowed(const security_policy& policy, const std::string& url);
bool is_message_origin_allowed(const security_policy& policy, const std::string& origin);
bool is_permission_allowed(const security_policy& policy, const std::string& permission_kind);  // always false in v1
```

### 5.5 `webview.hpp` — the WebView2 adapter interface (pure C++)

```cpp
struct webview_options {
  security_policy security;
  std::filesystem::path ui_folder;        // local UI assets (verified at startup)
  std::filesystem::path user_data_folder; // isolated WebView2 profile
};

// Resolves the ui/ folder from the executable path (GetModuleFileNameW),
// never from the current working directory (amendment 3). The host refuses
// to start if ui/index.html is missing or unreadable at that location.
qcore::result<std::filesystem::path> resolve_ui_folder();

class webview {
 public:
  virtual ~webview() = default;
  virtual qcore::result<void> create(void* parent_window) = 0;
  virtual qcore::result<void> navigate_home() = 0;          // the mapped UI only
  virtual qcore::result<void> reload() = 0;                 // recovery path
  virtual qcore::result<void> post_message(const std::string& json) = 0;
  virtual qcore::result<void> close() = 0;                  // Close() + release
  virtual void set_message_callback(std::function<void(std::string)> cb) = 0;
  virtual void set_process_failed_callback(std::function<void(int /*kind*/)> cb) = 0;
  virtual void set_navigation_callback(std::function<bool(const std::string&)> cb) = 0;
};

qcore::result<std::unique_ptr<webview>> make_webview(const webview_options& options);
```

- The real implementation (`src/webview.cpp` + `src/detail/`) is the **only** file that touches WebView2/COM. The tests use a `fake_webview` implementing the same interface.
- `ProcessFailed` kinds are mapped to a small enum at the boundary (`renderer`, `frame`, `browser`, `utility`, `gpu`, `unknown`) — the raw COM enum never leaks into public headers.
- **Zero White Flash:** the adapter sets the controller's `DefaultBackgroundColor` to the dark UI color (`#1D1D1D`, matching the window background) before the first navigation, so no white flash appears while the page loads.

### 5.6 `recovery.hpp` — recovery state machine (pure logic, headless-testable)

```cpp
enum class recovery_state { healthy, degraded, recovering, failed };
enum class process_failure_kind { renderer, frame, browser, utility, gpu, unknown };

class recovery {
 public:
  recovery_state state() const;
  // Returns the action the host must take: none / reload / show_fallback / shutdown.
  recovery_action on_process_failed(process_failure_kind kind);
  void on_recovered();
};
```

Rules (see §6.4 for the full table): renderer/frame failures reload the UI; `N = 3` failures inside `T = 60 s` → `failed` → safe fallback page + restart offer; a **browser-process** failure is not recoverable in place → safe shutdown with a distinct exit code (proposed: 4).

### 5.7 `diagnostics.hpp` — memory sampling

```cpp
struct diagnostics_snapshot {
  qcore::memory_snapshot memory;   // working_set_bytes, private_bytes, peak_working_set_bytes
  std::uint64_t uptime_ms = 0;
  std::uint32_t renderer_crashes = 0;
  std::uint32_t recoveries = 0;
};

qcore::result<diagnostics_snapshot> sample_diagnostics(const recovery& recovery_state_holder);
```

### 5.8 `host.hpp` — the facade (a class, not globals — amendment 4)

```cpp
// As built (corrected at close — the original sketch showed a
// result<host> factory, defaulted move operations, and no app_id;
// see §0.2).
struct host_options {
  std::string app_id;   // REQUIRED, non-empty (Wave 2, item 4): Windows app
                        // identity; host::create fails kInvalidArgument when
                        // empty. Derives the user-data folder + state file.
  window_options window;
  webview_options webview;
  std::uint64_t memory_warning_bytes = 512ULL * 1024 * 1024;  // 512 MiB
  std::uint32_t max_renderer_failures = 3;
  std::uint32_t renderer_failure_window_seconds = 60;
};

// The application host. One instance owns the window, the WebView2 adapter,
// the bridge, and the lifecycle/recovery machines. No global state: the
// bridge holds a non-owning pointer to this instance for host.shutdown.
class host {
 public:
  // Hardening (Wave 1): factories return result<std::unique_ptr<T>>.
  static qcore::result<std::unique_ptr<host>> create(
      const host_options& options);
  host(const host&) = delete;
  host& operator=(const host&) = delete;
  // DELETED (Wave 1): a wired host must never move — its callbacks
  // capture `this`; ownership transfers by moving the unique_ptr<host>.
  host(host&&) = delete;
  host& operator=(host&&) = delete;
  ~host();

  // Runs the whole application (message loop). Returns the process exit code.
  int run();
  // Starts the safe-shutdown sequence (called by the bridge on host.shutdown).
  qcore::result<void> request_shutdown();
  // App-layer extensibility (Wave 2, item 4): custom handlers + events.
  qcore::result<void> register_handler(std::string type,
                                       bridge::handler fn);
  qcore::result<void> register_handler(std::string type,
                                       bridge::handler fn,
                                       bridge::payload_validator validator);
  qcore::result<void> emit_event(const std::string& type,
                                 const json_value& payload);
};
```

`main()` is thin: install the crash handler → `host::create(options)` → on success `host.run()` → return its exit code. The app target is a **Windows GUI subsystem (`WIN32`)** executable (amendment 3) — no console window appears on direct launch.

Exit codes (proposed, fixed at implementation): `0` clean shutdown · `1` startup failure · `2` lifecycle/teardown failure · `3` WebView2 Runtime missing · `4` browser-process failure.

## 6. Structured messaging protocol — v1

### 6.1 Envelope (JSON, versioned)

Request (JS → C++):

```json
{ "v": 1, "id": "req-0007", "type": "host.ping", "payload": {} }
```

Response (C++ → JS):

```json
{ "v": 1, "id": "req-0007", "ok": true, "result": { "pong": true } }
{ "v": 1, "id": "req-0007", "ok": false, "error": { "code": "unknown_type", "message": "type is not registered" } }
```

Event (C++ → JS, one-way, no `id`):

```json
{ "v": 1, "type": "host.event.recovered", "payload": { "attempt": 1 } }
```

### 6.2 Validation pipeline (in order — first failure wins, message dropped, error logged)

1. **Origin**: `WebMessageReceived` source must equal the mapped host (`https://app.qassimz.local`). Anything else is dropped before parsing.
2. **Size**: raw message ≤ **64 KiB**. Larger → dropped with `error code: message_too_large`.
3. **JSON**: strict parse (no duplicate keys, no trailing data, depth ≤ 32). Failure → `error code: bad_json`.
4. **Envelope**: `v` must be `1` (anything else → `unsupported_version`); `id` non-empty string ≤ 64 chars; `type` non-empty string; `payload` must be an object. Unknown top-level fields → **rejected** (strict — `unexpected_field`).
5. **Type allowlist**: exact match against the registered handlers. Unknown → `unknown_type`.
6. **Payload schema**: per-type validation (required fields, types, ranges). Failure → `bad_payload`.
7. **Dispatch**: handler runs; its `result` becomes the response `result`, its `error` becomes the response `error`.

Error codes (fixed set, v1): `bad_origin`, `message_too_large`, `bad_json`, `unsupported_version`, `bad_envelope`, `unexpected_field`, `unknown_type`, `bad_payload`, `handler_failed`, `timeout` (client-side only).

### 6.3 Message types — v1 (minimal, proof-of-bridge)

| Type | Direction | Payload | Result | Notes |
|---|---|---|---|---|
| `host.ping` | JS → C++ | `{}` | `{ "pong": true }` | Connectivity proof. |
| `host.get_version` | JS → C++ | `{}` | `{ "version": "0.2.0", "commit": "<sha>", "webview2_sdk": "1.0.4370.26" }` | From `qcore::build_info` + the pinned SDK version. |
| `host.get_memory` | JS → C++ | `{}` | `{ "working_set_bytes": N, "private_bytes": N, "peak_working_set_bytes": N }` | `qcore::current_process_memory()`. |
| `host.shutdown` | JS → C++ | `{ "confirm": true }` | `{ "shutting_down": true }` | Starts the safe-shutdown sequence (§6.4). `confirm` must be `true` or the request is rejected. |
| `host.reload_ui` | JS → C++ | `{}` | `{ "reloaded": true }` | Reloads the WebView (the fallback page's Restart button, §6.4; also usable from the main UI). Reloads the local UI only — never a process restart. |
| `host.set_fullscreen` | JS → C++ | `{ "fullscreen": true }` | `{ "fullscreen": true }` | Explicit set (idempotent, testable). The UI toggle button calls it with the negated current state. |
| `host.event.recovered` | C++ → JS | `{ "attempt": N }` | — | Sent after a successful renderer recovery. |
| `host.event.memory_warning` | C++ → JS | `{ "working_set_bytes": N }` | — | Sent when sampling crosses the warning threshold. |

**Debug-only** (compiled out of Release entirely — `#ifdef` + handler not registered): `host.debug_crash_renderer` — navigates the WebView to `chrome://crash` to simulate a renderer crash for the operational test (§7.2). In Release the type is simply unregistered → `unknown_type`.

### 6.4 Lifecycle, shutdown, and recovery flows

**Startup** (`host::create` → `host::run`): `install_crash_handler` (done in `main()`) → create `window` → create WebView2 environment (runtime-missing → exit code 3, §4.2) → create controller → apply security settings → map virtual host → register message handlers → navigate home → `lifecycle: starting → running` → message loop.

**Safe shutdown** (close button / Alt+F4 / `host.shutdown`): `lifecycle: running → shutting_down` → `webview::close()` (controller `Close()`, release) → destroy window → `PostQuitMessage(0)` → `lifecycle: shutting_down → stopped` → `CoUninitialize()` → exit `0`. The logger is flushed before exit; the diagnostics handler stays installed until process exit (it is process-wide).

**Recovery** (renderer/frame `ProcessFailed`):

| Situation | Action |
|---|---|
| 1st–2nd renderer/frame failure within 60 s | `recovery: healthy → degraded → recovering` → `webview::reload()` → on success `recovered` + `host.event.recovered` to the UI |
| 3rd failure within 60 s | `recovery → failed` → load the local safe-fallback page (a static `ui/fallback.html`) with a **Restart UI** button → button posts `host.reload_ui` (Debug/Release both — it only reloads the local UI) |
| Browser-process failure | Not recoverable in place → log fatal → safe shutdown with exit code `4` |
| GPU/utility failure | Log warning, no reload (the renderer keeps running); counted in diagnostics |

## 7. WebView2 security rules (the list — enforced in `webview.cpp`, policy tested headless)

1. **Virtual host only**: the UI is served exclusively through `SetVirtualHostNameToFolderMapping("app.qassimz.local", <ui_folder>, COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS)` — the host name is the single allowed origin.
2. **Navigation**: `NavigationStarting` — allow only `https://app.qassimz.local/*` and `about:blank`; **cancel everything else** (`file://`, `http(s)://` external, `data:`, `chrome://` except the debug-only crash URL in Debug builds).
3. **Popups**: `NewWindowRequested` — always `Cancel` (defer + cancel; no new windows, no popups).
4. **Permissions**: `PermissionRequested` — **deny all** (geolocation, camera, microphone, notifications, clipboard, fullscreen element requests). No allowlist in v1.
5. **Context menu**: `AreDefaultContextMenusEnabled = false`; `ContextMenuRequested` suppressed.
6. **Script dialogs**: `AreDefaultScriptDialogsEnabled = false`; `ScriptDialogOpening` denied (no `alert`/`confirm`/`prompt` from the page).
7. **Downloads**: `DownloadStarting` — always cancel.
8. **DevTools**: `AreDevToolsEnabled = false` in Release; `true` in Debug only. Browser accelerator keys (`AreBrowserAcceleratorKeysEnabled`) `false` in Release, `true` in Debug.
9. **Zoom**: `IsZoomControlEnabled = false` (layout is fixed; DPI scaling is the host's job).
10. **Status bar**: `IsStatusBarEnabled = false`.
11. **Script**: `IsScriptEnabled = true` (the local UI needs JS) — explicitly allowed, local origin only.
12. **Messages**: `WebMessageReceived` — origin must be the mapped host; every message passes the §6.2 pipeline. No message is ever executed or evaluated — messages are **data only** (no `eval`, no script injection from C++).
13. **User-data folder**: isolated per-app — proposed `%LOCALAPPDATA%\QASSIMZ\host\WebView2` (not the default Edge profile, not shared with any browser). Created by the host; never wiped automatically.
14. **UI content**: the UI is self-contained — **no CDN, no external fonts/scripts/images, no network fetch**. `index.html` carries a CSP meta tag as defense-in-depth: `default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' data:; object-src 'none'; base-uri 'none'`.
15. **No remote debugging**: `AreDevToolsEnabled` false in Release covers the DevTools protocol; no `--remote-debugging-port` is ever passed.
16. **No host objects (amendment 4)**: `AreHostObjectsAllowed = false` — the page can never receive a COM host object (`AddHostObjectToScript` is never used). The bridge is **messages only** (§6).

## 8. Quality gates (same as Phase 02, plus host-specific)

- **C++20** everywhere (the `release-cxx23` preset stays build-only, as in Phase 02).
- **MSVC `/analyze` clean** and **clang-tidy 22.1.8 strict with `-- -k 0`** (kept from the Phase 02 polish) — the static-analysis job covers the new `qcore-host` sources and the app.
- **Header isolation**: CI grep step fails if any `include/qcore/host/*.hpp` includes `<windows.h>`, `<WebView2.h>`, or `<wil/...>`.
- **COM/WIL headers**: included only through `src/detail/webview2_include.hpp`; if clang-tidy flags the SDK headers, the fix is `HeaderFilterRegex` excluding the vcpkg installed include path (verified on the first static-analysis run — the green job is the proof, not a guess).
- **ASan**: the `.exe` builds in the `asan` config (build-test matrix gains the host targets). WebView2 is out-of-process, so ASan covers the host process only — that is the intended scope.
- **No new dependencies beyond `webview2` (+ its `wil`) and `gtest`.** No JSON library, no UI framework, no HTTP server.
- **The `.exe` must build in Debug / Release / ASan** (and `release-cxx23` build-only), and the headless tests must pass in all three test configs.

## 9. Test plan

### 9.1 Automated in CI (headless — no real WebView2, no window)

GTest suite `qcore-host` (new test target, runs in the existing `build-test` matrix):

| Area | Cases |
|---|---|
| Protocol (§6.2) | valid request → correct response; every validation step failing (bad origin, oversize, bad JSON, duplicate keys, trailing data, depth > 32, wrong version, missing/empty/oversize `id`, unknown field, unknown type, bad payload per type); response echoes the request `id`; error codes exact. |
| Security policy (§7, pure predicates) | navigation allow/deny table (mapped host, `about:blank`, `file://`, external `https`, `data:`, `chrome://`); origin allow/deny; permission always denied. |
| Lifecycle FSM (§5.2) | every legal transition; every illegal transition rejected with `err()`; `failed` is terminal except to `stopped`. |
| Recovery FSM (§5.6) | single renderer failure → reload action; 2nd within window → reload; 3rd within window → fallback action; failures outside the window do not accumulate; browser failure → shutdown action; `on_recovered()` resets the counter. |
| Bridge dispatcher | handler registry (duplicate registration rejected); correlation (response `id` matches); unknown type; handler returning `err()` → structured error, no crash. |
| Diagnostics | `current_process_memory()` returns `ok` with sane values on Windows CI (`working_set_bytes > 0`, `peak >= working_set`). |
| Build | the `qassimz-host.exe` links and builds in Debug / Release / ASan / `release-cxx23` (build-only). |

CI changes (in implementation, not in this plan): `ci.yml` gains the host test target in the existing jobs (no new job needed except the two new steps: the header-isolation grep and the informational runtime probe). First Phase 03 CI run will be slower (vcpkg installs `webview2` + `wil` once; the binary cache then covers it).

### 9.2 Operational on Windows (real machine — the user's Windows 11 Pro)

The operational tests run on the **CI artifacts** (Release and Debug builds downloaded from the run, §11.5 — `qassimz-host.exe` + `WebView2Loader.dll` + `ui/`), not on a local build. The WebView2 Runtime is already on the machine (Windows 11 preinstalls it).

Runbook `docs/PHASE_03_OPERATIONAL_TESTS.md` (written during implementation). Each item has a pass/fail criterion:

1. **Launch** — double-click the `.exe` → window opens (1280×800), UI loads, status shows `host.ping` OK, version line shows the current version + commit + SDK `1.0.4370.26`.
2. **Safe shutdown** — close button, then Alt+F4, then the UI's Shutdown button → process exits, no dump file, no lingering `qassimz-host.exe` in Task Manager.
3. **Restart** — launch → quit → launch again → UI loads, no "profile locked" error (user-data folder reuse works).
4. **Resize** — drag edges/corners, maximize/restore → WebView fills the window, no blank areas, no crash.
5. **Fullscreen** — toggle (F11 / UI button) → borderless fullscreen on the current monitor → toggle back → previous size/position restored.
6. **DPI change** — move the window between monitors with different scaling (or change the scale in Settings) → window resizes to the suggested rect, UI stays crisp (no blur, no oversized/undersized chrome).
7. **Renderer crash simulation** — Debug build, UI button "Simulate renderer crash" (`host.debug_crash_renderer` → `chrome://crash`) → `ProcessFailed` fires → UI reloads → recovery banner appears (`host.event.recovered`) → app keeps running.
8. **Recovery exhaustion** — crash the renderer 3 times within 60 s → fallback page appears with the Restart UI button → button reloads the real UI.
9. **Browser-process crash** (Debug only, `chrome://inducebrowsercrashforrealz`) → host shuts down safely with exit code `4` and a fatal log line (no dump, no hang).
10. **Runtime missing** — (only if a test machine without the runtime is available) → clear message box + exit code `3`, no crash.

## 10. Risks and open questions (need the user's decision)

| # | Question / risk | Decision (approved by the user, 2026-11-29) |
|---|---|---|
| Q1 | Virtual host name | **Approved:** `https://app.qassimz.local` (fixed in `security_policy`). |
| Q2 | User-data folder | **Approved:** `%LOCALAPPDATA%\QASSIMZ\host\WebView2`, persistent, never auto-wiped. |
| Q3 | DevTools in Debug | **Approved:** enabled in Debug only; disabled in Release. |
| Q4 | App / exe name | **Approved:** `qassimz-host.exe`, window title `QASSIMZ Host`. |
| Q5 | Version at close | **Approved:** bump project version `0.1.0 → 0.2.0` when Phase 03 closes. |
| Q6 | Exit codes | **Approved:** `0` clean · `1` startup failure · `2` teardown failure · `3` runtime missing · `4` browser-process failure. |
| R1 | WebView2 Runtime missing on a machine | Handled: clear error + exit code `3` (§4.2). |
| R2 | clang-tidy vs COM/WIL/SDK headers | Mitigation: detail wrapper + `HeaderFilterRegex` if needed; the green static-analysis job is the proof. |
| R3 | Renderer recovery loop (reload crashes again) | Bounded: 3-in-60 s → fallback page; no infinite reload. |
| R4 | First CI run slower (new vcpkg ports) | One-time cost; binary cache covers later runs. |

## 11. Delivery sequence (after approval — each step pushed separately, with the user's per-step approval, as in Phase 02)

1. **Wiring** — `vcpkg.json` (`webview2` dep) + root `CMakeLists.txt` (`add_subdirectory` for `qcore-host` and `apps/qassimz-host`) + app manifest (`.manifest` + `.rc`) + the **initial skeleton** (library + app targets that configure and build, with Step-1 wiring stubs clearly marked; the real contracts come in Step 2). The app target is `WIN32` (GUI subsystem) from the start, and the `ui/` path resolution (executable path, `GetModuleFileNameW`) is wired in the host from the start. Verify: `vcpkg install` resolves `webview2 1.0.4370.26` + `wil 1.0.260126.7` at the pinned baseline; the targets configure and build in CI.
2. **Pure-logic core** — public contracts (§5) + `lifecycle` / `security` / `bridge` / `recovery` implementation + GTest (§9.1). No WebView2 yet.
3. **WebView2 adapter** — `src/webview.cpp` + `src/detail/` + `window.cpp` + `host.cpp` (wiring).
4. **The app** — `apps/qassimz-host/src/main.cpp` + `ui/` (proof UI from scratch) + manifest.
5. **CI** — host tests in the matrix, header-isolation grep, runtime probe; first green run. **Runnable artifacts (amendment 2):** the CI run uploads two ready-to-run artifacts — `qassimz-host-release` and `qassimz-host-debug` — each containing `qassimz-host.exe` + `WebView2Loader.dll` + `ui/` (the `ui/` folder is copied next to the `.exe` by a CMake post-build copy from Step 4 onward). The user downloads them and runs the §9.2 operational tests directly, without a local build. (The artifacts do **not** include the WebView2 Runtime — it is already on the machine.)
6. **Operational verification** — the user runs the §9.2 runbook on his Windows 11 PC; fixes as needed.
7. **Close** — Phase 03 report (`docs/PHASE_03_FOUNDATION_AND_HOST.md`), version bump to `0.2.0`, tag `phase-03-complete` on the last green commit — after the user's explicit approval.

---

**End of plan. Awaiting the user's explicit approval before any `src/` code is written.**
