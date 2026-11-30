# Phase 03 — Native Windows Application Host (closing record)

**Status: CLOSED 2026-11-30 — CI run #34 green, 6/6 jobs, 288/288 tests, zero clang-tidy warnings.**
**Author: Muse (قاسم) — 2026-11-30.**
**Basis: Phase 02 formally closed on tag `phase-02-complete` (`ce6da34`, run #20 green, 6/6 jobs); plan `docs/PHASE_03_PLAN.md` approved 2026-11-29 ~20:04 EET (Q1–Q6 + 5 amendments).**
**Version at close: 0.2.0** (bumped from 0.1.0 in this close push — see §8).

## 1. What Phase 03 built

A real, runnable, native Windows application from scratch on the Phase 02 libraries — no ported code, no framework, no CDN.

| Part | Files | What it is |
|---|---|---|
| `engine/qcore-host` | 8 public headers (`include/qcore/host/`), 5+ implementations (`src/`), 6 `detail/` headers | The host library: Win32 window, WebView2 adapter, structured-messaging bridge, lifecycle + recovery state machines, security policy, memory sampling, host facade |
| `apps/qassimz-host` | `src/main.cpp` (thin: crash handler → `host::create` → `host.run()` → exit code), `qassimz-host.rc` (version info), `qassimz-host.manifest` (Per-Monitor V2) | The runnable `qassimz-host.exe` (`QASSIMZ Host`, app_id `QASSIMZ.Host`) |
| `apps/qassimz-host/ui/` | `index.html`, `app.css`, `app.js`, `fallback.html`, `fallback.js` | Proof UI from scratch (strict CSP, external CSS/JS only); bridge verified `host.ping` → `{"pong": true}`, `host.get_version` → `{"version","commit"}` |
| Tests | 9 `tests/*.cpp`, 288 tests in CI (281 local + 7 Windows-only) | Headless GTest suites for every pure-logic module + the 39 new window geometry/state tests (Step 4) |

Public headers stay pure C++20 + qcore types (no `<windows.h>` / `<WebView2.h>` / `<wil/...>` — isolation rule, plan §2.1). COM lives only in `src/` + `src/detail/`; WIL is used for RAII COM pointers only; STA UI thread; `qcore::result` everywhere fallible; no globals.

Approved decisions (plan §10, Q1–Q6): virtual host `https://app.qassimz.local`; user-data folder derived from `app_id`; DevTools Debug-only; exe `qassimz-host.exe`, title `QASSIMZ Host`; version bump 0.1.0 → 0.2.0 at close; exit codes 0 clean / 1 startup / 2 teardown / 3 Runtime missing / 4 browser-process failure. Five amendments frozen before implementation: protocol gains `host.reload_ui` + `host.set_fullscreen`; CI uploads runnable artifacts in Step 5; WIN32 GUI + `ui/` resolved from the exe path; `AreHostObjectsAllowed=false` + host as a class; Zero White Flash `#1D1D1D` + dark title bar (`DWMWA_USE_IMMERSIVE_DARK_MODE=20`, best-effort).

Protocol v1 (plan §6): envelope `{v,id,type,payload}`, strict validation pipeline, error codes `bad_origin` / `message_too_large` / `bad_json` / `unsupported_version` / `bad_envelope` / `unexpected_field` / `unknown_type` / `bad_payload` / `handler_failed` / `timeout`; bridge logs type+id+size only, NEVER payload contents; own minimal strict JSON parser, arrays rejected. Security §7 (16 rules). Lifecycle FSM (7 legal transitions) + Recovery FSM (renderer failure → reload; 3 in 60 s → fallback page; browser-process failure → exit 4).

## 2. Delivery — the four steps

Each step pushed separately with the user's per-step approval, as in Phase 02.

### 2.1 Step 1 — build wiring (run #23, 46296916812, ALL 6 GREEN)

Library + app targets that configure and build in CI. Two fixes on the way: `find_package` per consumer directory (35293ddc — the vcpkg `webview2` target is directory-scoped, NOT GLOBAL) and the manifest as a CMake source via `/MANIFESTINPUT` only, `.rc` stripped to comment-only (35a67100 — duplicate `MANIFEST` resource `CVT1100`).

### 2.2 Step 2 — public contracts (run #25, 46304621972, ALL 6 GREEN, 203/203)

8 public headers, 5 implementations, 6 GTest files (109 tests). Clang-tidy fix pushed as bd1f39dd (5 enums → `uint8_t`, webview copy/move deleted, exactly 1 justified `NOLINT`).

### 2.3 Step 3 + hardening (runs #26–#31; CLOSED on run #31, 46326060241, ALL 6 GREEN, 18m56s)

The window, WebView2 adapter, bridge, lifecycle, recovery, security, diagnostics, and host facade — plus the 8-item hardening package (see §5). The run history:

- **Run #26 — FAILED all 6:** `WebView2.h(54)` C2146, COM prerequisites missing. **Copilot's fix** (`#include <objbase.h>` before `WebView2.h` in `webview2_include.hpp`) arrived as **draft PR #2**; architectural review APPROVED it; user-approved merge → `ca70bc35`. (Collaboration rule, user 2026-11-30 ~00:57 EET: Muse = architectural lead and final reviewer of every change to `main`; Copilot = helper only for direct MSVC/Win32 CI build errors; after ANY Copilot intervention the user tells Muse immediately and Muse reviews architecturally before continuing.)
- **Run #29 (46321232976) — FAILED all 6:** C2146 gone, but a Step 3 bug of mine — four WebView2 methods called on base interfaces that live on derived ones (`SetVirtualHostNameToFolderMapping` → `ICoreWebView2_3`; `add_ContextMenuRequested`/`remove_` → `_11`; `add_DownloadStarting`/`remove_` → `_4`; `put_AreBrowserAcceleratorKeysEnabled` → `ICoreWebView2Settings3`) + `window.cpp` C2664 (`IDI_APPLICATION`/`IDC_ARROW` are `MAKEINTRESOURCE` `LPSTR` vs `LPCWSTR` params). User's fix direction (01:20 EET): webview fix approved; for `window.cpp` NO `reinterpret_cast` — define `UNICODE`/`_UNICODE` PRIVATE on `qcore-host` in `CMakeLists.txt` (verified safe: all other Win32 calls are explicit `W`). Pushed as `57c1721f`.
- **Run #30 (46322886714) — 5/6 GREEN:** only static-analysis failed — clang-tidy, 30 warnings in 6 files (user supplied the complete list + exact fixes). Tidy batch pushed as `fa6a4287` (9 files, incl. NEW `detail/log_best_effort.hpp` — `log_best_effort_noexcept` helper closing 14 exception-escape warnings + the empty catch; `webview_bounds`/`window_message`/`client_rect_request` structs; ONE dual-name `NOLINT` in `lparam_to_ptr<T>`; second `client_rect_to_window_rect` call site in `window::create()` found by final grep).
- **Run #31 (46326060241) — ALL 6 GREEN, 18m56s:** build-test 249/249 debug/release/asan (cxx23 build-only by design), static-analysis green with ZERO clang-tidy warnings + analyzed-build 249/249, crash-test green (`0xC0000005` as expected, dump+PDB verified, evidence 1.36 MB). Only warnings: 6 pre-existing Node 20 deprecations. **Step 3 CI proof complete.**

### 2.4 Step 4 — proof app, window state, configurable min size (runs #32–#34; CLOSED on run #34)

16 files, pushed as `e45eca4a` (user-approved 2026-11-30 ~02:57 EET): real `main.cpp` (app_id `QASSIMZ.Host`, title `QASSIMZ Host`, crash-handler install to `%LOCALAPPDATA%\QASSIMZ.Host\crashes`, fail-loud on install failure); proof UI (`index.html`, `app.css`, `app.js`, `fallback.html`, `fallback.js`); window state save/restore (`detail/window_geometry.hpp` + `detail/window_state.hpp`, 39 new tests); configurable min client 960×600 (supersedes 800×600); `window_state.json` at `%LOCALAPPDATA%\QASSIMZ.Host\host\window_state.json` (atomic temp-file + replace, save while the HWND is still valid, both close paths funnel through `request_shutdown()`; screen coordinates saved consistently — `rcNormalPosition` converted with the `(rcWork − rcMonitor)` offset, per the user's binding note). Initial client 1280×800 DIPs clamped to `rcWork`, centered on first launch; saved rect validated against still-connected monitors (intersection ≥ 100×100).

- **Run #32 (46332012503) — FAILED all 6, 4m9s:** ONE root cause, my bug in `main.cpp(93)`: `created` was declared `const`, then `std::move(created).take_value()` — `take_value()` is `&&`-qualified → C2662. Fix pushed as `98b1acf7` (drop `const` + NOTE comment citing run #32; user approved the push and explicitly declined Copilot for this case).
- **Run #33 (46334424363) — 5/6 GREEN:** static-analysis FAILED on 2 clang-tidy error families: `window_state.hpp` `parse_int`/`parse_bool` → `bugprone-easily-swappable-parameters`; `test_host_window_geometry.cpp` 8× `bugprone-unchecked-optional-access` on `parsed->...` after `ASSERT_TRUE` (clang-tidy does not model `ASSERT_TRUE` as a guard). Fix WITHOUT `NOLINT`: `parse_int`/`parse_bool` now return `std::optional<int>`/`std::optional<bool>`; both tests use an explicit `if (!parsed.has_value()) { FAIL(); return; }` guard + `const auto& state = parsed.value();`.
- **Run #34 (46339831523) — ALL 6 GREEN, 19m25s — CLOSING RUN.** See §3.

## 3. CI run #34 — CLOSING RUN, ALL 6 JOBS GREEN (2026-11-30)

Commit `070e93c3` (fix run #33 + `docs/CI_GUARDRAILS.md` + local-gate fixes). Workflow `CI`, 19m25s total. URL: https://github.com/ahmedqassimtv-commits/qassimz-core/actions/runs/46339831523

| Job | Time | Result |
|---|---|---|
| build+test (windows-msvc-debug) | 1m58s | 288/288, `100% tests passed`, test time 9.91 s |
| build+test (windows-msvc-release) | 3m6s | 288/288, `100% tests passed`, test time 4.86 s |
| build+test (windows-msvc-asan) | 2m54s | 288/288, `100% tests passed`, test time 11.92 s |
| build+test (windows-msvc-release-cxx23) | 3m3s | Build green; Test step skipped by design (`run-tests: false`) |
| static-analysis (MSVC /analyze + clang-tidy) | 19m21s | **ZERO clang-tidy warnings** (Build with clang-tidy 13m51s, 86/86 steps); /analyze step 3m11s green; analyzed-build test 288/288, 12.63 s |
| crash-test (release, no ASan) | 4m12s | Green — see §3.1 |

New tests 249–287 are the 39 window geometry/state tests (`WindowGeometryClamp.*`, `WindowGeometryCenter.*`, `WindowVisibility.*`, `WindowPlacement.*`, `WindowGeometryResolve.*`, `WindowStateSerialize.*`, `WindowStateParse.*`); test #288 is `pdb-files-exist`. Only warnings on the run page: 6× Node.js 20 deprecations (pre-existing; `ci.yml` deliberately unchanged per the user's 2026-11-30 decision — no official Node 24 version of `ilammy/msvc-dev-cmd` exists and the repo is unmaintained since March 2024).

### 3.1 Crash-test offline proof (run #34)

Artifact `crash-test-evidence`, 4 files, 1,421,252 bytes (1.36 MB), id 15342285681, SHA-256 `5e4f7b4a958bb797514da6822a143cad03062c601882b66a85b6c9cbb90ca4b3`. Log: `crash-test terminated with 0xC0000005 as expected`. All three hard gates passed:

- Dump `qcore-crash-7276.dmp`, 37,924 bytes, `MDMP` magic.
- Report `qcore-crash-7276.json`, 3,419 bytes: version `0.1.0` (the version at commit `070e93c3` — the bump to 0.2.0 lands in this close push; run #35 will be the first to record `0.2.0`), `git_commit` `070e93c`, `exception_code` `0xC0000005`, `exception_address` `0x00007FF68E7CE860`, `module_base` `0x00007FF68E7C0000`, `timestamp` `2026-11-30T02:20:19Z`, `working_set_bytes=26796032`, `stack_trace` contains `deliberate_null_crash`.
- Symbols `qcore-crash-test.pdb`, 6,221,824 bytes.

## 4. Hardening package (Step 3, in `52e7e13c`)

1. Factories return `result<std::unique_ptr<T>>`; `result.hpp` gained `T&& value() &&` + `T take_value() &&` (strictly additive); host move ops deleted.
2. Exit codes as named constants; `1001` appears exactly once in the tree.
3. `bad_payload` fixed at root: per-type validator hook (`bridge::payload_validator`, 3-arg `register_handler`; exported `validate_empty_payload` / `validate_confirm_true` / `validate_fullscreen_payload`).
4. App identity isolated: title default neutral `"Host"`, class `L"QCORE_HOST_WINDOW"`, `kDefaultAllowedHost` `"app.qassimz.local"`; `host_options.app_id` REQUIRED non-empty (create fails `kInvalidArgument` when empty, before COM init); user-data folder precedence: explicit `webview.user_data_folder` as-is, else `%LOCALAPPDATA%\<app_id>\host\WebView2`.
5. ONE portable `src/detail/utf8.hpp` strict codec; zero `MultiByteToWideChar`/`WideCharToMultiByte` remain; 15 tests incl. Arabic path `C:\Users\قاسم\Documents\QASSIMZ\host\WebView2`.
6. Initial DPI: `AdjustWindowRectExForDpi` at system DPI at creation; `options.width`/`height` are the desired CLIENT size (user-confirmed).
7. `WM_ENDSESSION`: cleanup runs ONLY when `wParam != 0`; host closes webview synchronously + `logger::flush()` (5 s bounded drain, user-confirmed acceptable); `WM_QUERYENDSESSION` deliberately not handled.
8. Manifest `<compatibility>` Win10/11 GUID `{8e0f7a12-bfb3-4fe8-b9a5-48fd50a15a9a}` was already present; `main.cpp` `wWinMain` has SAL annotations.

## 5. Local validation at close

- **Tests:** 281/281 ×3 configs (Debug / NDEBUG / ASan+UBSan) in the Linux sandbox, re-run after the close edits (the 7 remaining tests are Windows-only `#ifdef _WIN32`).
- **Local clang-tidy gate** (`docs/CI_GUARDRAILS.md` §1, first full application): 25 platform-independent TUs, clang-tidy 18.0 (sandbox) vs CI 22.1.8. Result: 23 PASS; 2 FAIL in pre-existing files, both fixed — `diagnostics.cpp` `std::free(symbols)` → `reinterpret_cast<void*>` (Linux-only code CI can never see; `static_cast` was still flagged by the check) and `test_qcore_foundation.cpp` `std::move(const err)` → `static_cast<const result<int>&&>(err)` (preserves the const&&-overload test intent) — plus 1 documented local-18-only divergence: alias-CTAD through `scope_guard` (g++ and MSVC accept it; CI 22.1.8 passed the identical file in run #31; a deduction guide was tried and reverted — clang-tidy 18 rejects it too; allowlisted in `~/workspace/qc-gate.sh` with the run #31 evidence). The gate script is `~/workspace/qc-gate.sh`; the test script is `~/workspace/qc-verify-step4.sh`.
- **Win32 dry review** (`CI_GUARDRAILS.md` §3): `window.cpp` / `host.cpp` / `webview.cpp` / `main.cpp` / `.rc` reviewed against `/W4 /permissive- /analyze` + clang-tidy by reading (they do not compile on Linux); the local gate + dry review are both complete for this push.
- **CI_GUARDRAILS** (permanent operational rule, user 2026-11-30 ~03:45 EET, from Phase 04 onward): local clang-tidy gate with `-warnings-as-errors` on platform-independent files, zero warnings before any push; Zero-Surprise Rules (no swappable params, no `opt->` in tests, no exception escape/empty catch, no wrong `const`/unnecessary copies, Arabic paths via Wide APIs only); mandatory dry review of Win32-only files. Saved in `docs/CI_GUARDRAILS.md` (pushed with the run #33 fix, `070e93c3`).

## 6. Known issues (open, none blocking)

(a) `host.shutdown` response is best-effort (controller closes before the response posts; process exits anyway).
(b) Exit-code precedence unspecified.
(c) `SetTimer` failure after `webview->create()` started destroys the adapter mid-chain.
(d) `ScriptDialogOpening` denial = returning without `Accept()` (SDK type has NO `put_Handled` — verified against Microsoft Learn).
(e) ~~Plan doc staleness (§3 rc-manifest line, §5.1/§5.8 factory sketches)~~ — **CORRECTED at this close** (plan §0.2; the Phase 02 report §6.4 "run #19" → run #20 + the `upload-artifact` Node 20 source correction were applied in the same push).

## 7. Phase 03 success criteria — ALL MET on CI run #34 (2026-11-30)

- [x] Native Windows host builds and runs from scratch on Phase 02 libs (Steps 1–4, runs #23/#25/#31/#34).
- [x] Proof UI loads over the virtual host with a verified bridge (`host.ping`, `host.get_version`).
- [x] 288/288 tests in CI (debug/release/asan/analyzed build); 39 new window geometry/state tests.
- [x] Zero clang-tidy warnings + MSVC `/analyze` green (static-analysis, run #34).
- [x] Crash-test offline proof: real non-empty analysable dump + JSON + PDB, tied to the build version/commit (run #34, §3.1).
- [x] Window state save/restore + configurable min size proven in CI (Step 4, 39 tests).
- [x] Version bumped 0.1.0 → 0.2.0 (§8); Phase 03 report written (this file); deferred doc corrections applied (§6(e)).

## 8. Version bump 0.1.0 → 0.2.0 (this close push)

| File | Change |
|---|---|
| `CMakeLists.txt` | `project(... VERSION 0.1.0)` → `0.2.0` |
| `vcpkg.json` | `"version": "0.1.0"` → `"0.2.0"` |
| `engine/qcore-base/src/version.cpp` | `kMinor` 1 → 2 (`version_string()` builds from components) |
| `engine/qcore-base/include/qcore/version.hpp` | Comments `0.1.0` → `0.2.0` |
| `engine/qcore-base/tests/test_qcore_base.cpp` | `EXPECT_EQ(version_string(), "0.1.0")` → `"0.2.0"` |
| `apps/qassimz-host/qassimz-host.rc` | `FILEVERSION`/`PRODUCTVERSION` `0,1,0,0` → `0,2,0,0`; `FileVersion`/`ProductVersion` `"0.1.0.0"` → `"0.2.0.0"` |

Historical records keep their contemporary versions (Phase 01/02 reports describe runs at 0.1.0 — correct as written). The tag `phase-03-complete` is created by the user on his PC (the connector has no tag tool) on the close commit, after the close CI run goes green.

## 9. Operational tests (Windows — the user's PC)

No separate runbook file was written (`PHASE_03_OPERATIONAL_TESTS.md` never created — plan §3 corrected at close). The operational checks are: run the Release artifact (`qassimz-host.exe` + `WebView2Loader.dll` + `ui/`) on the user's Windows 11 Pro, verify the window opens at 1280×800, PerMonitorV2 DPI behavior, save/restore across restarts (move/resize/maximize, then relaunch), fullscreen toggle, fallback page on renderer kill (3 failures → fallback), and the dark title bar. These remain open for the user's PC test — CI cannot do them.
