// qcore::host::host — the application host facade (Phase 3, Step 2).
//
// Declaration only in this step: the wiring (diagnostics install -> window
// -> webview -> loop) lands in Step 3 (host.cpp). The host is a CLASS, not
// globals (amendment 4): one instance owns the window, the WebView2 adapter,
// the bridge, and the lifecycle/recovery machines. No global state.
//
// Exit codes (§5.8, fixed): the named kExit* constants below — main()
// returns host::run()'s result directly and never uses a raw number.
//
// main() stays thin: install the crash handler -> host::create(options) ->
// on success host.run() -> return its exit code. create() returns
// result<std::unique_ptr<host>> directly, so main() just uses it and maps
// the named runtime-missing error (kErrorWebView2RuntimeMissing,
// webview.hpp) to kExitRuntimeMissing — no wrapping in unique_ptr, no raw
// numbers.
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/host/activation.hpp"
#include "qcore/host/bridge.hpp"
#include "qcore/host/lifecycle.hpp"
#include "qcore/host/recovery.hpp"
#include "qcore/host/webview.hpp"
#include "qcore/host/window.hpp"
#include "qcore/result.hpp"

// Forward declarations that have to sit at global scope. A nested-namespace
// definition written inside namespace qcore::host, `namespace qcore::storage {
// ... }`, does not mean qcore::storage: it declares qcore::host::qcore::storage
// and introduces a namespace called qcore inside qcore::host, after which every
// `qcore::result<...>` later in this header resolves to the nested one and finds
// no result in it. So the storage connection database() lends the app layer is
// declared here, and the header still stays free of the storage headers.
namespace qcore::storage {
class database;
}  // namespace qcore::storage

namespace qcore::host {

// Process exit codes (§5.8, fixed at implementation; plan §10 Q6) — the
// SINGLE home for these values. main() returns host::run()'s result
// directly and never depends on a raw number:
//   kExitClean            clean shutdown
//   kExitStartupFailure   startup failure
//   kExitTeardownFailure  lifecycle/teardown failure
//   kExitRuntimeMissing   WebView2 Runtime missing
//   kExitBrowserFailure   browser-process failure
inline constexpr int kExitClean = 0;
inline constexpr int kExitStartupFailure = 1;
inline constexpr int kExitTeardownFailure = 2;
inline constexpr int kExitRuntimeMissing = 3;
inline constexpr int kExitBrowserFailure = 4;

// The WebView2-Runtime-missing error code is canonically defined in
// webview.hpp as kErrorWebView2RuntimeMissing; it is visible in
// this header through that include and is NOT redefined here — one
// canonical definition, no second literal. (An alias under the same name
// would be a redefinition in this namespace, and an alias under a
// different name would give one value two names for no benefit.) The host
// maps it to kExitRuntimeMissing (see on_startup_failed in host.cpp).

// Maps a startup error to the process exit code (§5.8): a missing
// Runtime (kErrorWebView2RuntimeMissing) and a too-old Runtime
// (kErrorWebView2RuntimeTooOld, PR C) both exit kExitRuntimeMissing
// — the remediation is identical (install the current Runtime).
// Every other startup error, including an unparseable Runtime
// version string, is kExitStartupFailure. This is the ONE mapping:
// the async path (on_startup_failed in host.cpp) and the sync path
// (main.cpp, via host::create's preserved error) both call it, so
// the two paths cannot drift apart. Inline in the header so the
// mapping is unit-testable without the Win32 host TU.
inline int exit_code_for_startup_error(const qcore::error& error) {
  if (error.category == "host.webview" &&
      (error.code == kErrorWebView2RuntimeMissing ||
       error.code == kErrorWebView2RuntimeTooOld)) {
    return kExitRuntimeMissing;
  }
  return kExitStartupFailure;
}

// User-visible worker state (defined below); forward-declared so
// host_options can carry the failure callback by reference.
struct host_worker_status;

struct host_options {
  // Application identity (Wave 2, item 4): qcore-host carries NO
  // hardcoded app name, id, icon, or user-data path. A future app
  // rebrands entirely through these options plus host::register_handler
  // / host::emit_event, with NO qcore-host edit:
  //   * app_id (REQUIRED, non-empty): the Windows application identity.
  //     Passed to SetCurrentProcessExplicitAppUserModelID in
  //     host::create (taskbar / toast identity, shell32) and used to
  //     derive the default WebView2 user-data folder (see below).
  //     host::create() fails with kInvalidArgument when it is empty,
  //     and with kInternal when the AppUserModelID call itself fails;
  //     there is deliberately NO silent default — a wrong identity is
  //     worse than a loud startup failure. The value must also be
  //     usable as a single folder name (no path separators). The
  //     QASSIMZ application sets app_id "QASSIMZ.Host" in
  //     apps/qassimz-host (Step 4), which derives the user-data folder
  //     %LOCALAPPDATA%\QASSIMZ.Host\host\WebView2 and the window-state
  //     file %LOCALAPPDATA%\QASSIMZ.Host\host\window_state.json.
  //   * window.title / window.icon_resource_id: the window title and
  //     icon (window.hpp). An empty title falls back to "Host".
  //   * webview.user_data_folder: when non-empty, this EXPLICIT path
  //     is used as-is and app_id is not consulted for the folder. When
  //     empty (the default), the folder is derived from app_id:
  //     %LOCALAPPDATA%\<app_id>\host\WebView2 (created by the host,
  //     never auto-wiped).
  //   * webview.security.allowed_host: the virtual host; defaults to
  //     kDefaultAllowedHost ("app.qassimz.local", security.hpp) and is
  //     overridable — the host fills it in only when the caller left
  //     it empty, and never overwrites a caller-supplied value.
  std::string app_id;
  window_options window;
  webview_options webview;
  std::uint64_t memory_warning_bytes = 512ULL * 1024 * 1024;  // 512 MiB
  std::uint32_t max_renderer_failures = 3;
  std::uint32_t renderer_failure_window_seconds = 60;
  // Bounded teardown (Issue #28): the running-path teardown is
  // synchronous (WebView2 controller Close + COM releases can block
  // on a loaded machine). A watchdog thread bounds it: if teardown
  // has not finished within this deadline, the host logs the stuck
  // step, flushes the log, and terminates the process with
  // kExitTeardownFailure. Zero disables the watchdog (teardown is
  // then unbounded, as before). This is a backstop against a wedged
  // process, not an exit budget for a healthy one.
  //
  // REG-230 sizing (15000 -> 30000): the number is allocated, not measured.
  // The bounded parts of the ordered teardown are the window-state save (2 s,
  // window_state_write_deadline) and the worker stop (6 s, kStopDeadline), so
  // everything left over belongs to WebView2 Close: 7 s at the old deadline,
  // 22 s here. The first CI evidence on the close landed at 15 s or more on a
  // Windows asan leg (webview_close started, killed 15 s later, no completion
  // record), so the old budget classified a slow close as a hang. In CI that
  // is a red build with no measurement; in production it is TerminateProcess
  // with kExitTeardownFailure, which the next start reports as a teardown
  // failure. The apps do not override this: a backstop each app can silently
  // tighten is not a backstop. If a kill ever happens at this deadline, close
  // can wedge and the answer is to take the close off the critical path, not
  // to raise this number again. See REG-230.
  std::chrono::milliseconds teardown_watchdog_deadline{30000};
  // ORDER D: bound on the WebView2 startup chain. Teardown has its
  // watchdog; startup had none, so a stalled environment or controller
  // creation waited until the caller's own budget expired and reported
  // a bare timeout. The host arms a timer for this long at create();
  // on expiry the adapter fails startup naming the stalled hop, routed
  // through the same on_startup_failed surface. A trip no longer ends the
  // process: the host records the failure and stays alive in the `degraded`
  // state, so a slow web layer cannot stop the editor from opening. The
  // number lives in exactly one place, kDefaultStartupDeadline in webview.hpp
  // (120 s, 4.5x the worst measured cold start). Zero disables the deadline.
  std::chrono::milliseconds startup_deadline{kDefaultStartupDeadline};
  // Test seam forwarded to the adapter: stall before the environment
  // request so the deadline path can be driven deterministically.
  bool stall_environment_for_test = false;
  // REG-197: the window-state save's file work runs on a helper thread and is
  // abandoned when it overruns this deadline, so a stalled filesystem costs
  // the saved frame instead of the process. Deliberately far below
  // teardown_watchdog_deadline: a skipped save is logged and restores
  // nothing, while the watchdog's answer to a slow teardown is the process
  // disappearing. Zero means the write runs inline with no bound of its own
  // (the watchdog is then the only bound), the same meaning zero has for
  // teardown_watchdog_deadline.
  std::chrono::milliseconds window_state_write_deadline{2000};
  // Storage bring-up (Phase 06 Step 1): the secured data directory
  // the host opens its storage stack under (instance lock, journal,
  // settings, database, cache — see storage_runtime.hpp). Empty =
  // storage disabled: an explicit opt-in for embedders/tests that
  // run the host without persistence. The shipped app always sets
  // it. When set, storage opens FIRST in create() (before COM and
  // the window): an unrecoverable storage failure fails create()
  // with the original storage error, and the single-instance lock
  // is owned by the storage runtime, not the app.
  std::filesystem::path storage_root;
  // Worker supervision (Phase 06 Step 2): when true, create()
  // starts a worker_supervisor (job-object launch of
  // qassimz-ipc-worker, versioned handshake, bounded restart) and
  // waits a bounded time for its first outcome. The worker is a
  // degradable feature: a failed first outcome does not fail
  // create() — the state is logged, exposed through
  // worker_status(), and emitted to the UI. Storage still opens
  // first, so a second instance fails on the instance lock before
  // any worker launches. Default false: embedders/tests that do
  // not opt in run without a worker, unchanged. The shipped app
  // sets it true.
  bool enable_worker = false;
  // Enables the E1 first-frame result route for an app that owns the picker.
  bool enable_first_frame = false;
  // Worker executable path. Empty = qassimz-ipc-worker.exe beside
  // the host executable (the shipped layout).
  std::filesystem::path worker_exe_path;
  // Worker failure notification (Phase 06 Step 2 fix): invoked on
  // the UI thread the first time the worker state becomes
  // `failed` after the host is running — once per failure
  // episode, not repeatedly while it stays failed; a recovery
  // to `running` re-arms it. A worker already failed at
  // create()'s first outcome does NOT fire it: that failure is
  // part of the startup state the app surfaces at create()
  // time. A failure landing after that wait fires once the host
  // is running. Delivery is posted through the window message
  // loop (never inside the timer poll that detects it), so the
  // app may show UI from the callback. Exceptions from the
  // callback are contained and logged by the host.
  std::function<void(const host_worker_status&)> on_worker_failed;
  // Degradation notification (Phase 06): invoked on the UI
  // thread, through the window message loop, once per
  // degradation episode after startup — a worker failure
  // episode, or a storage error recorded after the host reached
  // `running` — with a short human-readable reason. The same
  // episode also emits the bridge event `host.degradation`
  // carrying the reason and the current status snapshot.
  // Startup degradations are NOT delivered here: they are part
  // of the startup state (storage_status()/worker_status() at
  // create() time) and are reported exactly once there. The
  // app owns the UI (the shipped app shows one owned warning
  // box per episode). Exceptions are contained and logged.
  std::function<void(const std::string& reason)> on_degraded;
  // Worker binary verification (Phase 06 Step 3): before every
  // launch the supervisor verifies the worker exe — Authenticode
  // signature against this pinned signer thumbprint (SHA-256 of
  // the signer leaf certificate DER), then the signed worker
  // manifest through the pinned Ed25519 keys and the storage
  // rollback guard. Unset thumbprint = not configured: the
  // worker fails closed with kSecurityNotConfigured, visibly,
  // until a code-signing certificate exists. Signed verification
  // needs the storage rollback guard, so enable_worker with
  // require_signed_worker but no storage_root leaves the worker
  // down with a logged creation failure (rollback state must
  // persist; an in-memory guard would silently defeat it).
  std::optional<std::array<std::uint8_t, 32>> worker_signer_thumbprint;
  // Secure default true. Only tests (unsigned test worker) and
  // embedders with their own verification set this false; the
  // shipped app never does. The supervisor logs the opt-out.
  bool require_signed_worker = true;
  // Activation records (ORDER 54, Stage 1, PR 3): directory polled on a
  // dedicated timer for handoff records dropped by a second process. Empty
  // by default, which disables activation completely (embedders and tests).
  // When set, host::create() validates and secures it before any record is
  // read; failure is a named startup failure, never a silent disable.
  std::filesystem::path activation_root;
  // Optional callback invoked on the UI thread after an activation record
  // is consumed, stored as the pending document, and emitted as
  // host.document_open. Exceptions from the callback are contained and
  // logged by the host.
  std::function<void(const activation_request&)> on_activation;
};

// User-visible storage state (Phase 06 Step 1): what the bridge
// event "host.storage_status" carries to the UI. Plain data only —
// no storage types cross into this header.
struct host_storage_status {
  bool enabled = false;
  bool degraded = false;
  std::vector<std::string> notes;
};

// User-visible worker state (Phase 06 Step 2): what the bridge
// event "host.worker_status" carries to the UI. Plain data only —
// no IPC types cross into this header.
struct host_worker_status {
  // True when the worker was requested (host_options.enable_worker),
  // whether or not a supervisor exists: "requested but failed to
  // create/start" (state "failed", failure_reason set) is
  // distinguishable from "never requested" (enabled false, state
  // "disabled").
  bool enabled = false;
  // worker_state_name() value, or "disabled" when never requested.
  std::string state = "disabled";
  std::uint32_t restart_count = 0;
  std::uint32_t worker_pid = 0;
  // "failed" state only (worker_status::degraded()).
  bool degraded = false;
  // Why the worker is not running: the supervisor creation/start
  // error, or the terminal failure. Empty when running or never
  // requested.
  std::string failure_reason;
  // Most recent failure, "code: message" text; empty when none.
  std::string last_error;
  // Supervisor log lines dropped because the log sink threw
  // (observable evidence of a broken log path; 0 when healthy).
  std::uint64_t dropped_log_lines = 0;
};

// Forward-declared so host.hpp stays free of storage headers; the
// definition lives in storage_runtime.hpp and host.cpp owns the
// unique_ptr<storage_runtime> (host's destructor is out-of-line).
class storage_runtime;
// The connection database() lends the app layer is forward-declared at global
// scope above this namespace, for the reason stated there. host.hpp stays free
// of the storage headers; a caller that uses the connection includes
// qcore/storage/database.hpp itself.
// Same pattern for the worker supervisor (worker_supervisor.hpp).
class worker_supervisor;
namespace detail { struct first_frame_host_state; }

// REG-197: the record a teardown-watchdog termination leaves behind. The
// watchdog terminates the process without unwinding anything, so nothing in
// the exiting process can report what happened: storage never gets to write
// its clean-shutdown flag, the app never sees kExitTeardownFailure, and the
// user sees the window disappear. The watchdog writes this record before it
// terminates, and the next start can read it and say what happened instead
// of treating the exit as a mystery.
struct teardown_failure_record {
  // The teardown step that overran, e.g. "save_state".
  std::string step;
  // Why the process was terminated, as a short machine-readable token:
  // "teardown-watchdog".
  std::string reason;
  // The exit code the process was terminated with (kExitTeardownFailure).
  int exit_code = 0;
};

class host {
 public:
  // Builds the host: COM init, window, WebView2 adapter, bridge handlers,
  // memory timer. Returns result<std::unique_ptr<host>> — the caller owns
  // the host outright; main() just uses it and maps the named
  // runtime-missing error (kErrorWebView2RuntimeMissing, webview.hpp) to
  // kExitRuntimeMissing. The unique_ptr moves out of the result via
  // qcore::result<T>::take_value() (Phase 03 hardening, Wave 1) — the old
  // raw-pointer shape is gone. The host object itself NEVER moves after
  // wiring: its bridge/window/webview callbacks capture `this`, and the
  // adapter stores on_ready/on_startup_failed with no setter to re-point
  // them, so a by-value move after create() would dangle every callback —
  // hence the move operations are deleted below and ownership is
  // transferred by moving the unique_ptr<host>, never the host itself.
  // On failure returns err() and nothing is left allocated (COM is
  // uninitialized again, the window is destroyed).
  static qcore::result<std::unique_ptr<host>> create(
      const host_options& options);

  host(const host&) = delete;
  host& operator=(const host&) = delete;
  // Deleted (Wave 1): with unique_ptr factories the host object itself
  // never moves — the defaulted move operations the Step 3 tree declared
  // were dead code on a wired host, and keeping them invited exactly the
  // dangling-callback move they warned about. Nothing moves a host: the
  // only transfer is the unique_ptr<host> out of create()'s result.
  host(host&&) = delete;
  host& operator=(host&&) = delete;
  ~host();

  // Runs the whole application (message loop). Returns the process exit
  // code. Must be called on the thread that called create(): the window
  // and the WebView2 STA belong to that thread's message queue, so a
  // loop pumped anywhere else would never see their messages. run()
  // fails loudly (kExitStartupFailure) on the wrong thread instead of
  // blocking forever.
  int run();

  // What startup actually did, readable from any thread after create().
  //
  // `state` is the lifecycle state; `failure_message` is empty when the web
  // layer came up and carries the hop-naming verdict when it did not
  // (degraded). `progress` is the hop timing the adapter recorded. The app
  // reads this to decide what to show; diagnostics_snapshot carries the same
  // fact so a support bundle explains itself.
  struct startup_status {
    lifecycle_state state = lifecycle_state::created;
    startup_progress progress{};
    std::string failure_message;
  };
  [[nodiscard]] startup_status startup_status_snapshot() const;
  // Starts the safe-shutdown sequence (called by the bridge on
  // host.shutdown). Safe to call from any thread: off the UI thread the
  // request is marshaled to the window (WM_CLOSE), so the teardown and
  // the WM_QUIT always happen on the UI thread that pumps run()'s loop
  // — PostQuitMessage only reaches the calling thread's queue, so a
  // direct cross-thread call would leave run() blocked forever.
  // D-08: on the UI thread the teardown itself is POSTED to the
  // message loop (perform_shutdown runs there), never executed
  // inside the requesting handler — the handlers that call this
  // (WM_CLOSE callback, host.shutdown, ProcessFailed) belong to
  // objects the teardown destroys.
  qcore::result<void> request_shutdown();

  // REG-197: reads and removes the record a teardown-watchdog termination left
  // next to the window-state file. Returns nullopt when the last exit was
  // clean, when no window-state file is configured, or when the record cannot
  // be read; the record is removed on read, so one termination is reported
  // once. Safe to call any time after create(): the file belongs to a
  // previous process, not to this host's teardown.
  [[nodiscard]] std::optional<teardown_failure_record>
  take_teardown_failure_record();

  // Current lifecycle state (HOST-09: tests and diagnostics read
  // the state machine without owning it).
  lifecycle_state current_state() const { return lifecycle_.state(); }

  // Storage state for the app layer / diagnostics (Phase 06 Step
  // 1): enabled=false when storage_root was empty; degraded with
  // human-readable notes when a storage feature recovered or was
  // disabled at open. The same state is emitted to the UI as the
  // "host.storage_status" bridge event once the host is running.
  host_storage_status storage_status() const;

  // The authoritative database connection, or nullptr when storage is
  // disabled (host_options::storage_root empty) or create() has not
  // finished. UI thread only, like the storage runtime it belongs to: a
  // database is confined to the thread that opened it, and that is the
  // thread bridge handlers run on, so an app handler may use this
  // directly. The app layer owns its own tables (the home screen's
  // recent list, for one); a second connection to qassimz.db would be a
  // second writer to state the instance lock and the migration path
  // already govern, so the host lends its connection instead of the app
  // opening one.
  qcore::storage::database* database() noexcept;

  // Native window handle (HWND as void*), for the app layer to
  // own its dialogs to the host window. Null before create()
  // finishes or after teardown. UI thread only.
  void* window_handle() const noexcept;

  // Worker state for the app layer / diagnostics (Phase 06 Step
  // 2): enabled=false when enable_worker was false. Thread-safe
  // (the supervisor publishes mutex-guarded snapshots), so it may
  // be read from any thread. The same state is emitted to the UI
  // as the "host.worker_status" bridge event at running and on
  // every change (polled on the memory timer — no cross-thread
  // callback into the UI thread).
  host_worker_status worker_status() const;

  // Sends one request to the worker supervisor and blocks until the
  // reply arrives or `timeout` expires (ORDER 57). UI-thread only:
  // refuses a call made from inside a worker callback with
  // kInvalidArgument. Returns err(kIpcNotConnected, 1011) when the
  // worker was not enabled or the supervisor is stopped, and
  // err(kIpcTimeout, 1010) if `timeout` expires first. Never waits
  // longer than `timeout`.
  qcore::result<std::vector<std::uint8_t>> call_worker_sync(
      std::string type, std::vector<std::uint8_t> payload,
      std::chrono::milliseconds timeout);

  // UI-thread only. Starts one asynchronous preview from a path selected
  // by native host UI. Never call with a renderer-supplied path.
  qcore::result<void> request_first_frame(const std::filesystem::path& selected);
  // Queues the modal picker out of the WebView callback. Its return value
  // means queued, not selected. A canceled selection emits no ready event.
  qcore::result<void> queue_first_frame_picker(std::function<qcore::result<bool>()> picker);

  // App-layer extensibility (Wave 2, item 4) — the two methods through
  // which a future app customizes the host WITHOUT modifying qcore-host.
  // Both are UI-thread-only (the bridge registry and the WebView2
  // adapter are not thread-safe; the host guarantees one UI thread, STA).
  //
  // register_handler: registers a custom message handler from the app
  // layer. Forwards to bridge::register_handler with the SAME
  // semantics: exact-match types, duplicate registration / empty type /
  // empty handler return err() (kInvalidArgument). The 3-argument form
  // adds a step-6 payload validator (bridge.hpp): a validator returning
  // false produces code "bad_payload" and the handler never runs. A
  // handler registered after run() starts takes effect for subsequent
  // messages; registering after request_shutdown() is harmless (no
  // message can arrive anymore) but pointless.
  qcore::result<void> register_handler(std::string type,
                                       bridge::handler fn);
  qcore::result<void> register_handler(std::string type,
                                       bridge::handler fn,
                                       bridge::payload_validator validator);
  // emit_event: sends a one-way event to the UI from the app layer —
  // bridge.make_event(type, payload) + webview post_message. `payload`
  // must be an object (err kInvalidArgument otherwise). When the webview
  // is not ready yet (before create() finishes the adapter setup, or
  // after shutdown closed it) returns err() (kInternal) and nothing is
  // posted: the app layer must handle that case (e.g. retry once the
  // host is running — there is no queueing here, by design: an event
  // the UI never received must not silently pile up). A post_message
  // failure from the adapter is returned as-is.
  qcore::result<void> emit_event(const std::string& type,
                                 const json_value& payload);

  // Pending activation state (ORDER 54, Stage 1, PR 3, UI thread only):
  // holds at most one pending document in memory until acknowledged by the
  // UI via host.ack_document_open. Reading does not clear it so page
  // reloads receive the document again.
  pending_document pending_document_state() const;
  bool ack_pending_document() noexcept;
  void set_pending_document(const activation_request& request);

 private:
  host() = default;

  // WM_ENDSESSION handler (Wave 3, item 7b): synchronous session-end
  // cleanup — closes the WebView2 controller and flushes the logger,
  // then returns promptly. See the implementation in host.cpp for the
  // exact sequence and what it deliberately does NOT do (no lifecycle
  // transition, no PostQuitMessage, no async work).
  void on_end_session();

  // Posts the "host.storage_status" bridge event (Phase 06 Step 1)
  // once the host is running: {enabled, degraded, notes} with the
  // degraded notes joined by newlines (qcore-json has no arrays).
  // A post failure is logged, never fatal — the state stays
  // available through storage_status().
  void emit_storage_status();

  // Posts the "host.worker_status" bridge event (Phase 06 Step 2)
  // and records the emitted snapshot as the change baseline for
  // the memory-timer poll. A post failure is logged, never fatal.
  void deliver_first_frame();
  void show_first_frame_picker();
  void reset_first_frame();
  void emit_worker_status();

  // Memory-timer poll (UI thread): emits host.worker_status when
  // the supervisor snapshot changed since the last emission. The
  // supervisor has no UI-thread callback by design — polling the
  // thread-safe snapshot keeps every UI touch on the UI thread.
  // Detection only: anything that must reach the user is queued
  // through note_degradation() and delivered by
  // deliver_degradations() in the message loop, never from
  // inside this timer path.
  void poll_worker_status();
  // Memory-timer poll (UI thread): queues a degradation when the
  // storage runtime records a new error after startup.
  void poll_storage_status();
  // Activation-timer poll (UI thread, ORDER 54 Stage 1 PR 3): scans
  // activation_root once, consumes at most one record, updates pending
  // state, emits host.document_open, and invokes on_activation.
  void poll_activation();
  // One queued degradation episode (D-28): snapshots worker and
  // storage state at queue time so deliver_degradations() reports
  // the state that caused the episode rather than re-reading live
  // state after an intervening recovery or state change.
  struct queued_degradation {
    std::string reason;
    host_worker_status worker;
    host_storage_status storage;
    bool worker_episode = false;
  };

  // Queues one degradation reason for message-loop delivery
  // (UI thread only). worker_episode marks the reason as the
  // worker-failure episode; worker_snapshot carries the exact
  // queue-time snapshot when already observed by the caller.
  void note_degradation(
      std::string reason, bool worker_episode,
      const host_worker_status* worker_snapshot = nullptr);
  // App-message handler: emits host.degradation for every
  // queued reason using its queue-time snapshot and invokes
  // on_degraded (and on_worker_failed for a worker episode).
  // Runs in the message loop proper.
  void deliver_degradations();
  // D-08: the shutdown teardown body, run only from the posted
  // kShutdownAppMessage in the message loop (never inside a
  // handler the teardown destroys).
  qcore::result<void> perform_shutdown();
  // D-22: clears window_handle_ and destroys window_ under
  // window_handle_mutex_ so cross-thread request_shutdown() can
  // never post WM_CLOSE to a destroyed or recycled HWND.
  void release_window();
  // One incoming web message: bridge dispatch + reply post. The
  // webview message callback forwards here.
  void handle_web_message(const std::string& raw);
#ifdef QASSIMZ_TESTING
 public:
  // Test seam (D-08): queues a simulated web message into the
  // message loop (UI thread) and records the bridge reply the
  // host posts for it.
  void simulate_web_message_for_test(std::string raw);
  std::string last_bridge_reply_for_test() const;
  // The reply the host posted for that envelope id, or empty. last_* above is
  // only the newest reply, and a loaded page's own traffic overwrites it.
  std::string bridge_reply_for_id_for_test(const std::string& id) const;
  // Test seam (D-09): notes a degradation exactly like the
  // internal producers do.
  void note_degradation_for_test(std::string reason) {
    note_degradation(std::move(reason), false);
  }
  // Test seam (D-05): access to the storage runtime so a test
  // can break and repair the database under a running host.
  storage_runtime* storage_for_test() { return storage_.get(); }
  // Test seam (D-28): access to the worker supervisor so a test
  // can drive a failure-and-recovery transition under a running host.
  worker_supervisor* worker_for_test() { return worker_.get(); }
  // Test seam (D-26 / D-28): runs poll_worker_status() directly on
  // the UI thread without waiting for the 5 s WM_TIMER interval.
  void poll_worker_status_for_test();
  // ORDER D: where the WebView2 startup chain has got to, for tests
  // that wait on running and must report the last hop on expiry.
  startup_progress startup_progress_for_test() const;
  // ORDER F: the startup failure message the host recorded, so a test can
  // assert the hop-naming line instead of trusting that it reached a log.
  std::string startup_failure_message_for_test() const;
  // Test seam: runs `action` on the UI thread (posted), so a
  // test can touch UI-thread-only state without racing the loop.
  void run_on_ui_for_test(std::function<void()> action);
  // Test seam (D-22): reads the cached cross-thread window_handle_
  // under window_handle_mutex_ so tests can verify it is cleared
  // on release.
  void* cached_window_handle_for_test() const;
  // Test seam (D-25): exact error code from worker supervisor
  // creation/start failure (0 when none), so tests assert the
  // error code instead of prose fragments in failure_reason.
  int worker_setup_error_code_for_test() const;
  // Test seams (ORDER 54 Stage 1 PR 3): observe activation timer ticks,
  // timer teardown, and the last emitted host.document_open JSON event,
  // and drive one activation poll directly on the UI thread.
  std::string last_document_open_event_for_test() const;
  std::uint64_t activation_timer_ticks_for_test() const;
  bool activation_timer_killed_for_test() const;
  void poll_activation_for_test();

 private:
#endif

  // Member order is load-bearing twice over: destruction runs
  // in reverse declaration order (storage_ is declared first
  // so it destructs LAST — the instance lock and the
  // clean-shutdown record outlive the window, the WebView2
  // adapter, and the worker, which uses storage's rollback
  // guard and identity secret), and the layout keeps padding
  // minimal (clang-analyzer-optin.performance.Padding).
  // Storage runtime (Phase 06 Step 1). Null when storage is
  // disabled.
  std::unique_ptr<storage_runtime> storage_;
  // Member order no longer carries the callback-safety rule: the
  // host destructor tears the UI down explicitly (worker ->
  // webview -> window, see host.cpp), so window_ and webview_ are
  // gone before bridge_, recovery_, options_ and lifecycle_ are
  // destroyed. The declaration order below is kept for the
  // padding rule only (clang-analyzer-optin.performance.Padding):
  // do not reorder members to "fix" teardown, and do not delete
  // the explicit resets in the destructor.
  // Worker supervisor (Phase 06 Step 2), declared before
  // window_ / webview_ so it destructs after them; ordered
  // shutdown stops it explicitly (worker_stop teardown step,
  // run() post-loop) and the destructor stops it defensively.
  // Null when the worker is disabled or failed to create.
  std::unique_ptr<worker_supervisor> worker_;
  std::unique_ptr<detail::first_frame_host_state> first_frame_;
  std::unique_ptr<window> window_;
  std::unique_ptr<webview> webview_;
  // ORDER D: the startup progress captured when startup settled (ready or
  // failed). The adapter that owns the live counters is reset during
  // teardown, so the capture is kept here: the failure message names the
  // hop while the adapter is alive, and this keeps the same answer
  // readable after it. Declared outside QASSIMZ_TESTING and in both
  // builds, because host::create captures it on the production path too
  // and class host keeps one layout in test and production builds (A-01).
  startup_progress settled_startup_progress_;
  // ORDER F: the startup failure message, kept for the same reason: the
  // adapter that produced it is reset during teardown.
  std::string startup_failure_message_;
  // Snapshot of the window's HWND (as void*, like window::native_handle)
  // for cross-thread request_shutdown() marshaling. Guarded by
  // window_handle_mutex_: set in create(), cleared alongside window_
  // destruction in release_window(), and read + posted under the same
  // lock in request_shutdown() so a cross-thread shutdown can never
  // post WM_CLOSE to a destroyed or recycled HWND (D-22). Lock order:
  // leaf mutex (no other host mutex exists; WM_DESTROY/WM_NCDESTROY
  // never re-enter host).
  //
  // F-02: release_window() holds this mutex across window_.reset()
  // (DestroyWindow), which synchronously delivers WM_DESTROY and
  // WM_NCDESTROY. That is safe ONLY because window.cpp's
  // WM_DESTROY/WM_NCDESTROY handling never calls back into the
  // host: no host callback may run under window_handle_mutex_.
  // A debug-build assertion in request_shutdown() (which locks
  // this mutex) trips if that constraint is ever broken.
  mutable std::mutex window_handle_mutex_;
  // F-02 debug tripwire: true while release_window() holds
  // window_handle_mutex_ across DestroyWindow. request_shutdown()
  // asserts it is false in debug builds — a host callback reached
  // from WM_DESTROY would otherwise deadlock on the mutex.
  std::atomic<bool> window_destroy_under_mutex_{false};
  void* window_handle_ = nullptr;
  // Degradation episodes queued for message-loop delivery (UI
  // thread only). note_degradation() snapshots worker/storage
  // state and appends; deliver_degradations() emits the bridge
  // event and invokes callbacks using each entry's snapshot.
  std::vector<queued_degradation> pending_degradations_;
  bool delivering_degradations_ = false;
  // N-01: true only while options_.on_degraded is executing
  // (set/cleared by a scope guard in deliver_degradations()).
  // While it is true, the shutdown path records the request and
  // defers perform_shutdown() until the callback frame is gone:
  // the callback may show a modal box whose nested loop would
  // otherwise dispatch the teardown under its own stack.
  bool degradation_delivery_active_ = false;
  // Last emitted worker snapshot key (UI thread only): the timer
  // poll emits host.worker_status only when this changes.
  std::string last_worker_event_key_;
  // Supervisor creation/start failure text (UI thread only):
  // non-empty when the worker was requested but no supervisor
  // is running because creation or start() failed. Surfaced
  // through worker_status().failure_reason so the startup
  // surface can show it.
  std::string worker_setup_failure_;
  // Last storage-error episode already queued as a
  // degradation: a new degradation queues only when the
  // runtime's episode number moves, so one episode notifies
  // once and a post-recovery failure always notifies.
  std::uint64_t last_storage_degradation_episode_ = 0;
  bridge bridge_;
  recovery recovery_;
  host_options options_;
  // REG-197: where the teardown watchdog writes its record, frozen at the end
  // of create() from options_.window.state_file. Shared and immutable, so the
  // watchdog and its detached helper can hold it past this host. Null when
  // there is no state file, or when create() did not get that far.
  std::shared_ptr<const std::filesystem::path> teardown_record_path_;
  // REG-197: the window-state file the teardown save writes, frozen at the
  // same point and for the same reason. Null: no state file, or create() did
  // not get that far; the save is then skipped and nothing else changes.
  std::shared_ptr<const std::filesystem::path> window_state_path_;
  pending_activation_state pending_activation_;
  activation_dedupe activation_dedupe_;
  // Pending process exit code (the named kExit* constants above).
  // request_shutdown() posts it as the WM_QUIT wParam; run() returns it
  // (or the loop's wParam, which is the same value).
  int exit_code_ = kExitClean;
  // Win32 thread id of the create() caller — the UI thread that owns
  // the window, the WebView2 STA, and run()'s message loop. Captured
  // in create(); read by run() (same-thread check) and by
  // request_shutdown() (cross-thread marshal decision). Atomic because
  // request_shutdown() may read it from any thread. Zero until create()
  // captures it; the host is not published before then.
  std::atomic<std::uint32_t> owner_thread_id_{0};
  lifecycle lifecycle_;
  // Worker-failure notification latch (UI thread only): true once
  // the current failure episode has been queued for delivery;
  // re-armed when the worker is observed running again. Set at
  // create() only when the worker was already terminally failed
  // at the first-outcome wait (the app's startup surface reports
  // that failure, so it must not fire again). A failure landing
  // after that wait — even before the host reaches `running` —
  // does NOT latch here: poll_worker_status queues it for
  // delivery at the first poll where the host is running, so it
  // is never swallowed.
  bool worker_failure_notified_ = false;
  // True once create() has successfully initialized COM; run() releases
  // it exactly once and clears the flag. The destructor deliberately does
  // not CoUninitialize (see host.cpp).
  bool com_initialized_ = false;
  // True when options_.activation_root was non-empty and secured at
  // create() time (ORDER 54 Stage 1 PR 3).
  bool activation_enabled_ = false;
  // Shutdown latch: set by request_shutdown() BEFORE it marshals the
  // request to the UI thread (and by the UI-thread path itself), so a
  // shutdown requested during startup can never be lost between the
  // post and its dispatch. on_ready checks it before moving to
  // `running` (a latched shutdown during `starting` aborts startup
  // instead), and run() checks it at loop entry. Run #142 showed the
  // failure mode this closes: the posted WM_CLOSE waited behind
  // WebView2 startup work while on_ready moved the host to `running`,
  // and the eventual teardown blocked unboundedly. Set once; never
  // cleared (shutdown is terminal).
  std::atomic<bool> shutdown_requested_{false};
};

}  // namespace qcore::host
