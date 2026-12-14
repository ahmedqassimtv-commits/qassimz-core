// engine/qcore-host/src/host.cpp — host wiring (Phase 3, Step 3).
//
// The host class wires the window, the WebView2 adapter, the bridge, and
// the lifecycle/recovery machines together (§2.2, §5.8, §6.3, §6.4 of the
// plan). One UI thread, STA: CoInitializeEx here, CoUninitialize at the
// end of run(). No globals, no exceptions across the boundary — every
// fallible call returns qcore::result or is checked and logged.
//
// SDK types arrive through exactly one include —
// detail/webview2_include.hpp (isolation rule, plan §2.1). No <windows.h>,
// <WebView2.h>, or <wil/...> include appears here directly.
//
// Ownership / lifetime (read before touching the callbacks):
//   * The host object is heap-owned (create() returns
//     result<std::unique_ptr<host>> — Phase 03 hardening, Wave 1). It
//     NEVER moves after wiring: every callback below captures the heap
//     address `self`, which is stable for the host's whole life. Moving
//     the host object would dangle them — the adapter stores
//     on_ready/on_startup_failed with no setter to re-point, so there is
//     no way to fix captures up after a move. The move operations are
//     deleted (see host.hpp). Ownership is transferred by moving the
//     unique_ptr<host>, never the host itself.
//   * Member-destruction order safety: bridge_ handlers capture `this`,
//     but by the time the host object is destroyed (after run() returns)
//     no callback can fire — the webview was closed and the window
//     destroyed during request_shutdown() (or the process is exiting on
//     the startup-failure path, with no message pumping left to deliver
//     anything). Destruction order helps too: webview_ (which holds the
//     adapter's callbacks) and window_ (which holds the window callbacks)
//     are declared after bridge_, so they are destroyed first.
//   * COM ownership: create() initializes COM (local RAII guard below —
//     every failure path after a successful init uninitializes); on
//     success ownership moves to the host (com_initialized_) and run()
//     releases it exactly once at the very end. The destructor
//     deliberately does NOT CoUninitialize (see ~host()).
//   * Exit codes: the named kExit* constants in host.hpp (0 clean ·
//     1 startup failure · 2 teardown failure · 3 WebView2 Runtime
//     missing · 4 browser-process failure). No raw exit-code literal
//     appears in this file.
#include "detail/first_frame_result.hpp"
#include "detail/log_best_effort.hpp"
#include "detail/state_directory.hpp"
#include "detail/utf8.hpp"
#include "detail/webview2_include.hpp"
#include "teardown_watchdog.hpp"

#include "qcore/host/host.hpp"

#include "qcore/host/diagnostics.hpp"
#include "qcore/host/security.hpp"
#include "qcore/host/storage_runtime.hpp"
#include "qcore/host/worker_supervisor.hpp"
#include "qcore/ipc/auth.hpp"
#include "qcore/ipc/first_frame.hpp"
#include "qcore/ipc/protocol.hpp"
#include "qcore/ipc/transport.hpp"
#include "qcore/resource.hpp"
#include "qcore/logging.hpp"
#include "qcore/security/process_hardening.hpp"
#include "qcore/verify.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#ifdef QASSIMZ_TESTING
#include <map>
#endif
#include <memory>
#include <mutex>
#include <new>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace qcore::host {

namespace {

#ifdef QASSIMZ_TESTING
// A-01: test-seam state lives in a side table keyed by host* rather than
// as #ifdef QASSIMZ_TESTING members on class host, so host keeps an
// identical data layout in both test and production builds.
struct host_test_state {
  std::string pending_test_message;
  std::string last_bridge_reply;
  // Every reply the host posts, keyed by the envelope id it answers. The
  // single-slot last_bridge_reply above is only the newest reply, and once a
  // real page is loaded its own startup traffic (host.get_version,
  // host.get_pending_document, host.get_crash_notice) overwrites that slot
  // faster than a test can read it.
  std::map<std::string, std::string> bridge_replies_by_id;
  std::function<void()> pending_test_action;
  int worker_setup_error_code = 0;
  std::string last_document_open_event;
  std::uint64_t activation_timer_ticks = 0;
  bool activation_timer_killed = false;
};

// The "id" of a bridge envelope as the serializer writes it: the first
// "id":"<value>" in the text. Test seams only - never used on the production
// path, and never asked to validate the JSON (the bridge already did).
std::string test_envelope_id(const std::string& json) {
  constexpr std::string_view kKey = "\"id\":\"";
  const std::size_t at = json.find(kKey);
  if (at == std::string::npos) {
    return {};
  }
  const std::size_t begin = at + kKey.size();
  const std::size_t end = json.find('"', begin);
  if (end == std::string::npos) {
    return {};
  }
  return json.substr(begin, end - begin);
}

// Intentionally leaked: host::~host() erases its own entry from this map,
// so the map and its mutex must outlive every static destructor. As
// function-local objects they were destroyed at exit while a host
// destructor could still re-enter them (ASan: heap-use-after-free in the
// map node, ORDER 54 Stage 1 PR 3).
std::mutex& host_test_state_mutex() {
  static std::mutex* mutex = new std::mutex();
  return *mutex;
}

std::map<const host*, host_test_state>& host_test_states() {
  static auto* states = new std::map<const host*, host_test_state>();
  return *states;
}
#endif

thread_local bool g_in_worker_callback = false;

class worker_callback_scope_guard {
 public:
  worker_callback_scope_guard() noexcept : previous_(g_in_worker_callback) {
    g_in_worker_callback = true;
  }
  ~worker_callback_scope_guard() noexcept { g_in_worker_callback = previous_; }
  worker_callback_scope_guard(const worker_callback_scope_guard&) = delete;
  worker_callback_scope_guard& operator=(const worker_callback_scope_guard&) =
      delete;
  worker_callback_scope_guard(worker_callback_scope_guard&&) = delete;
  worker_callback_scope_guard& operator=(worker_callback_scope_guard&&) =
      delete;

 private:
  bool previous_ = false;
};

// Source tag for every log record from this file.
inline constexpr const char* kLogSource = "host.host";

// (Exit codes live in host.hpp as the named kExit* constants — this file
// used to define its own local copies; Wave 1 removed the duplication.)

// WM_TIMER id + interval for memory sampling (§2.2: every 5 s).
inline constexpr std::uintptr_t kMemoryTimerId = 1;
inline constexpr unsigned int kMemorySampleIntervalMs = 5000;
// WM_TIMER id + interval for activation-record polling (ORDER 54 Stage 1 PR 3).
inline constexpr std::uintptr_t kActivationTimerId = 2;
// WM_TIMER id for the ORDER D startup deadline: armed at create(),
// killed when startup settles (ready or failed).
inline constexpr std::uintptr_t kStartupDeadlineTimerId = 3;

// The native start screen a degraded host paints. A plain sentence first: the
// hop report is for us, and it stays reachable through host::startup_status()
// and the support bundle rather than being the first thing a person reads.
inline constexpr wchar_t kDegradedStartScreenText[] =
    L"The editor could not load its web surface and is running without it.\n"
    L"\n"
    L"Startup detail is in the log and in the support bundle.";

// The one startup failure a person can act on, so it gets its own sentence
// instead of the generic one: a missing or too-old Runtime is an install, not
// a mystery.
inline constexpr wchar_t kDegradedRuntimeMissingText[] =
    L"The editor could not load its web surface because the Microsoft Edge "
    L"WebView2 Runtime is missing or out of date.\n"
    L"\n"
    L"The editor is running without it; install the Runtime to bring the "
    L"surface back.";
inline constexpr unsigned int kActivationPollIntervalMs = 200;
// App-message id (WM_APP + this) carrying degradation delivery
// out of the timer path into the message loop (Phase 06).
inline constexpr std::uint32_t kDegradationAppMessage = 1;
// D-08: app-message id carrying the shutdown teardown out of the
// handler that requested it (WM_CLOSE callback, host.shutdown
// bridge handler, ProcessFailed) into the message loop, so the
// teardown never runs on a stack that contains an object it
// destroys.
inline constexpr std::uint32_t kShutdownAppMessage = 2;
inline constexpr std::uint32_t kFirstFrameAppMessage = 5;
inline constexpr std::uint32_t kFirstFramePickerAppMessage = 6;
#ifdef QASSIMZ_TESTING
// Test seam (D-08): carries a simulated web message into the
// loop so tests can drive the bridge on a real host.
inline constexpr std::uint32_t kTestMessageAppMessage = 3;
inline constexpr std::uint32_t kTestActionAppMessage = 4;
#endif

// The Debug-only renderer-crash URL (§6.3).
inline constexpr const char* kDebugCrashUrl = "chrome://crash";

// REG-197: the file the teardown watchdog leaves next to the window-state
// file when it has to terminate the process. One line per field, fixed order,
// written and read only by this file:
//   reason=teardown-watchdog
//   step=save_state
//   exit_code=2
// Not JSON on purpose: host.cpp does not otherwise depend on qcore-json, and
// the reader only has to survive a record its own writer produced.
inline constexpr const char* kTeardownFailureFileName =
    "teardown_failure.txt";
inline constexpr std::size_t kTeardownFailureRecordMaxBytes = 512;

// Bounds what the watchdog may write into the record: the step name arrives
// as a string literal from the watchdog's atomic pointer, but a future step
// name with a space or a quote must not be able to produce a record the
// reader misparses.
std::string teardown_record_safe(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    const bool safe = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '_' || c == '-' ||
                      c == '.';
    out.push_back(safe ? c : '_');
  }
  return out;
}

// REG-197: writes the record the next start reads. Called on the watchdog
// thread from inside run_bounded, so it touches nothing but its own path copy
// and the file: no host member, no logger, no lock. Best effort by
// construction: termination follows whether or not this succeeds.
void write_teardown_failure_record(const std::filesystem::path* record_path,
                                   const char* step) noexcept {
  if (record_path == nullptr || record_path->empty()) {
    return;
  }
  try {
    const std::filesystem::path& path = *record_path;
    // REG-198: this does not create the directory: one made here, on the
    // termination path, would not be secured. host::create() provisions it
    // at start; if it is missing the record is simply not written. Write only
    // into a parent that is a real directory with no junction or symlink on
    // the way to it, the same boundary the save applies. The check is
    // non-recursive and touches no host member and no logger.
    if (detail::classify_state_directory(path.parent_path()).status !=
        detail::state_directory_status::present) {
      return;
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
      return;
    }
    out << "reason=teardown-watchdog\n"
        << "step=" << teardown_record_safe(step != nullptr ? step : "teardown")
        << "\n"
        << "exit_code=" << kExitTeardownFailure << "\n";
    out.flush();
  } catch (...) {
    // Best effort: the process is terminated either way. The return keeps the
    // catch non-empty for bugprone-empty-catch: a comment is not a statement.
    return;
  }
}

// REG-197: where the teardown watchdog leaves its record: next to the
// window-state file, or empty when the host has none. One definition, so the
// watchdog sites and the reader cannot drift apart.
std::filesystem::path teardown_failure_record_path(
    const host_options& options) {
  if (!options.window.state_file.has_value()) {
    return {};
  }
  return options.window.state_file->parent_path() /
         kTeardownFailureFileName;
}

// REG-197: the window-state file the teardown save writes, frozen the same way
// and for the same reason as the record path below: the save callable is
// handed to a detached helper and must own its path without copying one.
std::shared_ptr<const std::filesystem::path> make_window_state_path(
    const host_options& options) noexcept {
  try {
    if (!options.window.state_file.has_value()) {
      return nullptr;
    }
    return std::make_shared<const std::filesystem::path>(
        *options.window.state_file);
  } catch (...) {
    return nullptr;
  }
}

// REG-197: the path the watchdog writes to, built ONCE at the end of create()
// from the finished options and held as shared, immutable ownership. A
// destructor and a noexcept watchdog action must not allocate or copy a path,
// so they only copy this pointer (no allocation, cannot throw) and the helper
// that outlives the host keeps the path alive through its own reference.
// Null means no record: no state file, or the allocation failed here, where a
// failure only costs the record. Building it can throw, so it is built here
// and never in the destructor.
std::shared_ptr<const std::filesystem::path> make_teardown_record_path(
    const host_options& options) noexcept {
  try {
    if (!options.window.state_file.has_value()) {
      return nullptr;
    }
    return std::make_shared<const std::filesystem::path>(
        teardown_failure_record_path(options));
  } catch (...) {
    return nullptr;
  }
}

// The fallback page URL (§6.4) is DERIVED from the security policy's
// allowed_host at the use site ("https://" + allowed_host +
// "/fallback.html") — never a hardcoded host string. The default host
// is kDefaultAllowedHost (security.hpp); an overridden allowed_host
// moves the fallback page with it.

void log_host(qcore::logging::level severity, const std::string& message,
              std::vector<qcore::logging::field> fields = {}) {
  qcore::logging::logger::instance().log(severity, message, kLogSource,
                                         std::move(fields));
}

// REG-197: what one watchdog site tells the diagnostics, as named fields so
// two adjacent strings cannot be passed in the wrong order. Every member is a
// string literal or the step pointer the watchdog already stores (a literal),
// so the bundle is trivially copyable and safe to copy into a detached helper.
struct teardown_report {
  const char* step;     // the teardown step that was running; may be null
  const char* message;  // the fatal log line for this site
  const char* context;  // where the site is, for the stderr fallback line
};

// REG-197: what a teardown watchdog does after it fires, as one noexcept
// function, so the three watchdog actions cannot drift apart and none of them
// can let an exception escape: the action runs on the watchdog thread and
// its last step is TerminateProcess, which must be reached whatever the
// diagnostics do.
//
// announce_teardown_failure runs on the bounded helper thread. The record is
// written first and the fatal log second, so a logger that hangs on a lock
// the stuck UI thread holds cannot lose the record. Everything the log needs
// (the message, the field vector, the std::string) is built inside the try:
// an allocation failure there costs the log line and nothing else.
void announce_teardown_failure(
    const std::shared_ptr<const std::filesystem::path>& record_path,
    const teardown_report& report) noexcept {
  write_teardown_failure_record(record_path.get(), report.step);
  try {
    log_host(qcore::logging::level::fatal, report.message,
             {{"step", std::string(report.step != nullptr ? report.step
                                                           : "<unknown>")}});
    const qcore::result<void> flushed =
        qcore::logging::logger::instance().flush();
    static_cast<void>(flushed);  // best effort: termination follows
  } catch (...) {
    // The process is terminated either way. The return keeps the catch
    // non-empty for bugprone-empty-catch.
    return;
  }
}

// The whole watchdog action. `clean_shutdown_done` is re-checked before
// terminating so a clean exit that finished while the bounded work ran is
// never killed. The callable handed to run_bounded holds its own
// reference to the immutable path: the helper may be abandoned at the
// deadline and must not reach anything the teardown destroys, and copying a
// shared_ptr neither allocates nor throws. A null path skips the record only;
// the decision below still runs. Constructing that callable and starting the helper can
// throw; if they do the diagnostics are skipped and the process is still
// terminated, which is the one thing this function exists to guarantee.
void terminate_after_teardown_failure(
    const std::shared_ptr<std::atomic<bool>>& clean_shutdown_done,
    const std::shared_ptr<const std::filesystem::path>& record_path,
    const teardown_report& report) noexcept {
  if (clean_shutdown_done->load(std::memory_order_acquire)) {
    return;
  }
  bool announced = false;
  try {
    announced = detail::run_bounded(
        [record_path, report] {
          announce_teardown_failure(record_path, report);
        },
        std::chrono::milliseconds(2000));
  } catch (...) {
    announced = false;
  }
  if (!announced) {
    std::fprintf(stderr,
                 "qcore-host: teardown watchdog bounded log/flush failed or "
                 "timed out %s (step=%s)\n",
                 report.context,
                 report.step != nullptr ? report.step : "<unknown>");
    std::fflush(stderr);
  }
  if (clean_shutdown_done->load(std::memory_order_acquire)) {
    return;
  }
  TerminateProcess(GetCurrentProcess(),
                   static_cast<UINT>(kExitTeardownFailure));
}

qcore::error host_error(int code, const std::string& message) {
  return qcore::make_error(code, message, kLogSource);
}

const char* process_failure_kind_name(process_failure_kind kind) noexcept {
  switch (kind) {
    case process_failure_kind::renderer:
      return "renderer";
    case process_failure_kind::frame:
      return "frame";
    case process_failure_kind::browser:
      return "browser";
    case process_failure_kind::utility:
      return "utility";
    case process_failure_kind::gpu:
      return "gpu";
    case process_failure_kind::unknown:
      return "unknown";
  }
  return "unknown";
}

// UTF-8 -> UTF-16 goes through the shared detail/utf8.hpp helper
// (Wave 3, item 5): the local copy that used to live here is gone, and
// the user-data folder derivation below routes the app_id through
// detail::utf8_to_path (a UTF-8 std::string must never be appended to a
// path directly — path(std::string) reads narrow strings in the native
// ANSI encoding on Windows and mangles non-ASCII names).

// Owns one CoInitializeEx/CoUninitialize pair until dismissed. The host
// owns COM from create() until the end of run(): create() keeps a guard
// locally so every failure path after a successful CoInitializeEx
// uninitializes, and dismisses it on success — ownership then moves to
// the host, tracked by host::com_initialized_, and run() releases it.
// S_OK/S_FALSE are both ok (S_FALSE: COM was already initialized on this
// thread — the matching CoUninitialize is still required).
// N-01 scope guard: marks degradation_delivery_active_ for the
// duration of one on_degraded call and clears it on every exit
// path (return, exception) so the shutdown deferral can never
// stick. UI thread only, like the flag it owns.
class delivery_active_guard {
 public:
  explicit delivery_active_guard(bool& flag) noexcept : flag_(flag) {
    flag_ = true;
  }
  delivery_active_guard(const delivery_active_guard&) = delete;
  delivery_active_guard& operator=(const delivery_active_guard&) = delete;
  delivery_active_guard(delivery_active_guard&&) = delete;
  delivery_active_guard& operator=(delivery_active_guard&&) = delete;
  ~delivery_active_guard() { flag_ = false; }

 private:
  bool& flag_;
};

class com_init_guard {
 public:
  com_init_guard() = default;
  com_init_guard(const com_init_guard&) = delete;
  com_init_guard& operator=(const com_init_guard&) = delete;
  // Move operations are deleted too: the guard owns one
  // CoInitializeEx/CoUninitialize pair, which must never be transferred
  // (run #30: cppcoreguidelines-special-member-functions).
  com_init_guard(com_init_guard&&) = delete;
  com_init_guard& operator=(com_init_guard&&) = delete;

  qcore::result<void> init() {
    const HRESULT hr =
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (SUCCEEDED(hr)) {
      initialized_ = true;
      return qcore::result<void>::ok();
    }
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer),
                  "CoInitializeEx failed (HRESULT 0x%08X)",
                  static_cast<unsigned int>(hr));
    return qcore::result<void>::err(
        host_error(qcore::errors::kInternal, buffer));
  }

  void dismiss() noexcept { initialized_ = false; }

  ~com_init_guard() {
    if (initialized_) {
      CoUninitialize();
    }
  }

 private:
  bool initialized_ = false;
};

// REG-203: one place for the teardown step idiom, so the ordered path, the
// post-loop tail and the destructor produce identical records: report the step
// to the watchdog, log its start, run it, and log its completion with the
// elapsed time. REG-197 added the two log lines so that a step the watchdog
// kills is not a censored observation; that is the only way the watchdog
// deadline can ever be sized from evidence instead of from a guess. The log
// calls are best-effort here because a logging failure must not abort a
// teardown step, and in the destructor it must not escape.
template <typename Fn>
void run_teardown_step(detail::teardown_watchdog& watchdog, const char* step,
                       Fn&& fn) {
  watchdog.set_step(step);
  const auto started = std::chrono::steady_clock::now();
  detail::log_best_effort_noexcept([step] {
    log_host(qcore::logging::level::info, "teardown step started",
             {{"step", std::string(step)}});
  });
  fn();
  const auto elapsed_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - started)
          .count();
  detail::log_best_effort_noexcept([step, elapsed_ms] {
    log_host(qcore::logging::level::info, "teardown step completed",
             {{"step", std::string(step)},
              {"elapsed_ms", std::to_string(elapsed_ms)}});
  });
}

}  // namespace

// A host must NOT be moved after create(): its bridge/window/webview
// callbacks capture `this`, and moving would dangle them (the adapter's
// stored on_ready/on_startup_failed have no setter to re-point). The move
// operations are deleted in host.hpp; there are no definitions here.
// Ownership is transferred by moving the unique_ptr<host>, never the host
// itself.

// No CoUninitialize here: run() owns COM release (exactly once, only if
// init succeeded). If run() is never called after a successful create(),
// COM stays initialized until process exit — main() always calls run(),
// so this is only the create-without-run programming-error path, and the
// leak is benign at process exit. The worker supervisor is stopped
// defensively: ordered shutdown already stopped it, but a host
// destroyed without run() (create() failure paths after the worker
// started) must not leave a worker behind — stop() is idempotent
// and joins the pump thread before the supervisor destructs.
namespace detail {
struct first_frame_work {
  std::mutex mutex;
  std::shared_ptr<qcore::security::unique_file_handle> output;
  std::optional<qcore::result<std::vector<std::uint8_t>>> reply;
  HWND window = nullptr;  // guarded; reset before window destruction
  bool cancelled = false;
};
struct first_frame_host_state {
  first_frame_result_store store;
  std::shared_ptr<first_frame_work> active;
  std::function<qcore::result<bool>()> picker;
  std::uint64_t page_epoch = 0;
  bool picker_open = false;
  bool shutdown_deferred = false;
  std::uint64_t picker_epoch = 0;
};
}  // namespace detail

host::~host() {
  reset_first_frame();
  // Teardown order is explicit and load-bearing (D-01): member
  // declaration order (tidy padding order) destroys bridge_,
  // recovery_, options_ and lifecycle_ BEFORE window_ and
  // webview_, yet window/webview callbacks read those members.
  // So the UI objects are torn down here, at the top, while every
  // member they can touch is still alive: stop the worker first
  // (its callbacks reach the bridge), then close and reset the
  // webview against the live window, then reset the window. The
  // implicit member destruction that follows then has no UI
  // object left to call back into this host.
  // REG-203: one watchdog covers the whole body below, not only the worker
  // stop. The webview close and the window release run on this thread and can
  // block inside COM; before this they were the last teardown work with no
  // deadline at all, which is the "process that never exits" case the watchdog
  // exists to prevent. The action is the ordered path's action: record first,
  // bounded diagnostics, clean-finish re-check, TerminateProcess.
  auto clean_shutdown_done = std::make_shared<std::atomic<bool>>(false);
  const std::shared_ptr<const std::filesystem::path> teardown_record_path =
      teardown_record_path_;
  detail::teardown_watchdog watchdog(
      options_.teardown_watchdog_deadline,
      [clean_shutdown_done, teardown_record_path](const char* step) noexcept {
        terminate_after_teardown_failure(
            clean_shutdown_done, teardown_record_path,
            teardown_report{
                .step = step,
                .message =
                    "teardown watchdog fired in host destructor; "
                    "terminating the process",
                .context = "in destructor"});
      });
  static_cast<void>(watchdog.start());
  const auto destructor_step = [&watchdog](const char* step, auto&& fn) {
    run_teardown_step(watchdog, step, fn);
  };

  // A destructor must not let an exception escape: stop() and the log call
  // build allocating values, so contain both. The ordered shutdown path
  // already stopped the worker and reported any failure; this is the
  // defensive last resort, logged best-effort (the worker is still bounded by
  // its job object's kill-on-close when this process exits).
  destructor_step("worker_stop_destructor", [this] {
    if (worker_ == nullptr) {
      return;
    }
    try {
      const qcore::result<void> stopped = worker_->stop();
      if (!stopped.has_value()) {
        detail::log_best_effort_noexcept([&stopped] {
          log_host(qcore::logging::level::warning,
                   "worker stop in host destructor failed",
                   {{"error", stopped.error().message}});
        });
      }
    } catch (...) {
      detail::log_best_effort_noexcept([] {
        log_host(qcore::logging::level::warning,
                 "worker stop in host destructor threw");
      });
    }
  });

  // The webview owns asynchronous WebView2 startup. Close it explicitly while
  // the window is still alive, so the controller is shut down against a live
  // HWND and the adapter's own teardown runs in a defined place instead of
  // inside implicit member destruction. close() is idempotent (closed_); the
  // ordered shutdown path already ran it, this covers a host destroyed without
  // run().
  destructor_step("webview_close_destructor", [this] {
    if (webview_ == nullptr) {
      return;
    }
    try {
      (void)webview_->close();
    } catch (...) {
      detail::log_best_effort_noexcept([] {
        log_host(qcore::logging::level::warning,
                 "webview close in host destructor threw");
      });
    }
    webview_.reset();
  });

  destructor_step("window_release_destructor", [this] {
    try {
      release_window();
    } catch (...) {
      detail::log_best_effort_noexcept([] {
        log_host(qcore::logging::level::warning,
                 "window release in host destructor threw");
      });
      window_.reset();
    }
  });

  clean_shutdown_done->store(true, std::memory_order_release);
  watchdog.finish();
#ifdef QASSIMZ_TESTING
  try {
    const std::lock_guard<std::mutex> lock(host_test_state_mutex());
    host_test_states().erase(this);
  } catch (...) {
    (void)0;
  }
#endif
}

qcore::result<std::unique_ptr<host>> host::create(const host_options& options) {
  // App identity is REQUIRED (Wave 2, item 4, host.hpp): a non-empty
  // app_id drives the taskbar identity and the default user-data folder,
  // and there is deliberately no silent default. Checked before COM
  // init, so this failure path allocates nothing.
  if (options.app_id.empty()) {
    log_host(qcore::logging::level::fatal,
             "host::create called with an empty app_id");
    return qcore::result<std::unique_ptr<host>>::err(host_error(
        qcore::errors::kInvalidArgument,
        "app_id must not be empty: set host_options.app_id to the "
        "application's Windows identity"));
  }
  // HOST-07: app_id becomes a path segment (%LOCALAPPDATA%\<app_id>)
  // and a Windows identity, so it is validated before anything is
  // derived from it (see validate_app_id in security.hpp).
  {
    const qcore::result<void> app_id_valid = validate_app_id(options.app_id);
    if (!app_id_valid.has_value()) {
      log_host(qcore::logging::level::fatal, "invalid app_id",
               {{"error", app_id_valid.error().message}});
      return qcore::result<std::unique_ptr<host>>::err(
          host_error(qcore::errors::kInvalidArgument,
                     app_id_valid.error().message));
    }
  }

  // Storage bring-up (Phase 06 Step 1) opens FIRST — before COM and
  // the window — so an unrecoverable storage failure exits before
  // any UI exists and the single-instance lock is held before
  // anything else can touch the data directory. The original
  // storage error is returned unchanged (code + path-bearing
  // message) for main() to surface. Empty storage_root = storage
  // explicitly disabled (host.hpp).
  std::unique_ptr<storage_runtime> storage;
  if (!options.storage_root.empty()) {
    storage_runtime_options storage_options;
    storage_options.root = options.storage_root;
    storage_options.migrations = host_migrations();
    storage_options.max_schema_version = kHostSchemaVersion;
    qcore::result<std::unique_ptr<storage_runtime>> opened =
        storage_runtime::open(storage_options);
    if (!opened.has_value()) {
      log_host(qcore::logging::level::fatal, "storage bring-up failed",
               {{"error", opened.error().message},
                {"code", std::to_string(opened.error().code)}});
      return qcore::result<std::unique_ptr<host>>::err(opened.error());
    }
    storage = std::move(opened).take_value();
    // record_start() is part of startup, not a runtime nicety: a
    // failure here is a write failure on the authoritative database
    // that just opened, so it is unrecoverable — the host refuses
    // to run on storage it cannot write. (The runtime destructs on
    // this path, releasing the lock; clean_shutdown stays 0, which
    // is honest: this start never completed.)
    const qcore::result<void> started = storage->record_start();
    if (!started.has_value()) {
      log_host(qcore::logging::level::fatal,
               "storage start record failed",
               {{"error", started.error().message},
                {"code", std::to_string(started.error().code)}});
      return qcore::result<std::unique_ptr<host>>::err(started.error());
    }
    const storage_state storage_now = storage->state();
    for (const std::string& note : storage_now.degraded_notes) {
      log_host(qcore::logging::level::warning, "storage degraded",
               {{"note", note}});
    }
    if (!storage->previous_shutdown_was_clean()) {
      log_host(qcore::logging::level::warning,
               "previous host shutdown was not clean");
    }
    log_host(qcore::logging::level::info, "storage open",
             {{"degraded", storage_now.degraded ? "true" : "false"}});
  }

  // Worker bring-up (Phase 06 Step 2) starts AFTER storage: the
  // instance lock above is what refuses a second instance, and it
  // must be held before any worker launches. The worker is a
  // degradable feature — a failed first outcome (missing exe,
  // handshake timeout, crash loop) is logged and stays visible
  // through worker_status() / host.worker_status, but never fails
  // create(): the host runs without its worker rather than not
  // running at all. The bounded wait keeps startup honest: by
  // the time create() returns, the worker is either ping-proven
  // running or its failure is already recorded.
  std::unique_ptr<worker_supervisor> worker;
  bool worker_failed_at_startup = false;
  std::string worker_setup_failure;
#ifdef QASSIMZ_TESTING
  int worker_setup_error_code = 0;
#endif
  if (options.enable_worker) {
    worker_supervisor_options worker_options;
    worker_options.worker_exe = options.worker_exe_path;
    worker_options.logger = &qcore::logging::logger::instance();
    // Phase 06 Step 3: binary verification wiring. The rollback
    // guard and revocation store come from the storage runtime
    // (persistent across restarts); the pipe-name seed is the
    // DPAPI-protected host identity secret. An identity failure
    // already recorded a visible degraded note in storage state;
    // the supervisor then falls back to a random pipe suffix
    // with that note in view, never silently.
    worker_options.require_signed_worker = options.require_signed_worker;
    worker_options.worker_signer_thumbprint =
        options.worker_signer_thumbprint;
    if (storage != nullptr) {
      worker_options.rollback_guard = &storage->rollback_guard();
      worker_options.revocation_store = &storage->revocation_store();
      qcore::result<qcore::security::secret_buffer> identity =
          storage->host_identity_secret();
      if (identity.has_value()) {
        const std::span<const std::uint8_t> secret =
            identity.value().bytes();
        worker_options.pipe_name_seed.assign(secret.begin(),
                                             secret.end());
        for (const std::string& note : storage->state().info_notes) {
          log_host(qcore::logging::level::info, "storage",
                   {{"note", note}});
        }
      } else {
        log_host(qcore::logging::level::warning,
                 "host identity secret unavailable; worker pipe "
                 "name uses a random suffix",
                 {{"error", identity.error().message},
                  {"code", std::to_string(identity.error().code)}});
      }
    }
    auto worker_made = worker_supervisor::create(worker_options);
    if (!worker_made.has_value()) {
      // Requested but absent: record why, so worker_status()
      // carries it and the app's startup surface shows it
      // instead of the failure living only in this log line.
#ifdef QASSIMZ_TESTING
      worker_setup_error_code = worker_made.error().code;
#endif
      worker_setup_failure =
          "worker supervisor creation failed (error " +
          std::to_string(worker_made.error().code) +
          "): " + worker_made.error().message;
      log_host(qcore::logging::level::warning,
               "worker supervisor creation failed; host continues "
               "without a worker",
               {{"error", worker_made.error().message},
                {"code", std::to_string(worker_made.error().code)}});
    } else {
      worker = std::move(worker_made).take_value();
      const qcore::result<void> worker_started = worker->start();
      if (!worker_started.has_value()) {
#ifdef QASSIMZ_TESTING
        worker_setup_error_code = worker_started.error().code;
#endif
        worker_setup_failure =
            "worker supervisor start failed (error " +
            std::to_string(worker_started.error().code) +
            "): " + worker_started.error().message;
        log_host(qcore::logging::level::warning,
                 "worker supervisor start failed; host continues "
                 "without a worker",
                 {{"error", worker_started.error().message},
                  {"code", std::to_string(worker_started.error().code)}});
        worker.reset();
      } else {
        const auto outcome = worker->wait_first_outcome(
            worker_options.handshake_timeout +
            std::chrono::milliseconds{2000});
        if (!outcome.has_value()) {
          log_host(qcore::logging::level::warning,
                   "worker did not reach a first outcome within "
                   "the startup budget; supervision continues in "
                   "the background",
                   {{"error", outcome.error().message}});
        } else if (outcome.value().state == worker_state::running) {
          log_host(qcore::logging::level::info, "worker running",
                   {{"pid",
                     std::to_string(outcome.value().worker_pid)}});
        } else {
          const std::string worker_error =
              outcome.value()
                  .last_error.value_or(qcore::error{})
                  .message;
          log_host(
              qcore::logging::level::warning,
              "worker failed its first outcome; host continues "
              "degraded",
              {{"state",
                std::string(
                    worker_state_name(outcome.value().state))},
               {"error", worker_error}});
          // A worker already `failed` at the first outcome is
          // reported by the app's startup box, so the post-startup
          // failure notification starts latched for this episode.
          // A failure that lands later (after this wait) notifies
          // through poll_worker_status instead.
          worker_failed_at_startup =
              outcome.value().state == worker_state::failed;
        }
      }
    }
  }

  // Activation root validation (ORDER 54 Stage 1 PR 3, rules 55-56):
  // empty disables activation completely; non-empty must exist or be
  // creatable and secured before any record is read. Failure is a named
  // startup failure, never a silent disable.
  const qcore::result<bool> activation_prepared =
      prepare_activation_root(options.activation_root);
  if (!activation_prepared.has_value()) {
    log_host(qcore::logging::level::fatal,
             "activation_root validation or securing failed",
             {{"error", activation_prepared.error().message},
              {"code", std::to_string(activation_prepared.error().code)}});
    return qcore::result<std::unique_ptr<host>>::err(
        activation_prepared.error());
  }
  const bool activation_enabled = activation_prepared.value();

  com_init_guard com;
  log_host(qcore::logging::level::info, "com init starting");
  const qcore::result<void> com_init = com.init();
  log_host(qcore::logging::level::info, "com initialized");
  if (!com_init.has_value()) {
    log_host(qcore::logging::level::fatal, "COM initialization failed",
             {{"error", com_init.error().message}});
    return qcore::result<std::unique_ptr<host>>::err(com_init.error());
  }

  // Application identity (Wave 2, item 4): the taskbar / toast identity
  // for this process (shell32, Windows only). Set BEFORE the window is
  // created so the taskbar shows the right identity from the first
  // moment. A failure fails startup loudly — a wrong identity is worse
  // than a loud failure — and the com guard above uninitializes COM on
  // this path.
  const qcore::result<std::wstring> app_id_wide_result =
      detail::utf8_to_wide(options.app_id);
  if (!app_id_wide_result.has_value()) {
    log_host(qcore::logging::level::fatal,
             "app_id is not valid UTF-8",
             {{"app_id", options.app_id}});
    return qcore::result<std::unique_ptr<host>>::err(host_error(
        qcore::errors::kInvalidArgument,
        "app_id is not valid UTF-8: '" + options.app_id + "'"));
  }
  const std::wstring& app_id_wide = app_id_wide_result.value();
  const HRESULT app_id_hr =
      SetCurrentProcessExplicitAppUserModelID(app_id_wide.c_str());
  if (FAILED(app_id_hr)) {
    char buffer[96];
    std::snprintf(buffer, sizeof(buffer),
                  "SetCurrentProcessExplicitAppUserModelID failed "
                  "(HRESULT 0x%08X)",
                  static_cast<unsigned int>(app_id_hr));
    log_host(qcore::logging::level::fatal,
             "failed to set the application user model id",
             {{"error", buffer}});
    return qcore::result<std::unique_ptr<host>>::err(
        host_error(qcore::errors::kInternal, buffer));
  }

  // `new` (not make_unique): the default ctor is private, and only this
  // member function — not std::make_unique — may call it. nothrow: this
  // file never lets an exception cross the boundary.
  auto instance = std::unique_ptr<host>(new (std::nothrow) host());
  if (instance == nullptr) {
    return qcore::result<std::unique_ptr<host>>::err(host_error(
        qcore::errors::kInternal, "out of memory creating the host"));
  }
  instance->options_ = options;
  instance->activation_enabled_ = activation_enabled;
  instance->storage_ = std::move(storage);
  instance->worker_ = std::move(worker);
  instance->worker_failure_notified_ = worker_failed_at_startup;
  instance->worker_setup_failure_ = std::move(worker_setup_failure);
#ifdef QASSIMZ_TESTING
  {
    const std::lock_guard<std::mutex> lock(host_test_state_mutex());
    host_test_states()[instance.get()].worker_setup_error_code =
        worker_setup_error_code;
  }
#endif
  // The create() caller is the UI thread: it owns the window created
  // below, the WebView2 STA, and run()'s message loop. Capture its id
  // so run() can reject a wrong-thread call and request_shutdown() can
  // marshal cross-thread requests back here.
  instance->owner_thread_id_.store(
      static_cast<std::uint32_t>(GetCurrentThreadId()),
      std::memory_order_release);
  // Step 4: window-state file. The window is created below, so the path
  // must be resolved BEFORE window::create — and it must be resolved
  // here, not in the user-data-folder derivation further down (that runs
  // after the window exists). The path is
  // %LOCALAPPDATA%\<app_id>\host\window_state.json, derived with the
  // same SHGetKnownFolderPath + utf8_to_path steps as the WebView2
  // folder (Wave 3, item 5: the known-folder path stays wide end to
  // end; the app_id segment goes through detail::utf8_to_path). An
  // explicitly set window.state_file is respected (same precedence
  // pattern as webview.user_data_folder). This resolution is
  // BEST-EFFORT, unlike the WebView2 folder below: if the folder cannot
  // be resolved, the state file is simply left unset and the window
  // opens centered at the default size — the failure must not fail
  // startup (and an explicit webview.user_data_folder override must
  // not newly fail either).
  // Explicit (embedder-supplied) or derived by the host below: the REG-198
  // existing-directory check applies to the derived path only.
  const bool state_file_explicit =
      instance->options_.window.state_file.has_value();
  if (!instance->options_.window.state_file.has_value()) {
    wil::unique_cotaskmem_string local_app_data;
    const HRESULT folder_hr = SHGetKnownFolderPath(
        FOLDERID_LocalAppData, 0, nullptr, local_app_data.put());
    if (SUCCEEDED(folder_hr) && local_app_data.get() != nullptr) {
      const qcore::result<std::filesystem::path> app_id_path =
          detail::utf8_to_path(instance->options_.app_id);
      if (app_id_path.has_value()) {
        instance->options_.window.state_file =
            std::filesystem::path(local_app_data.get()) /
            app_id_path.value() / "host" / "window_state.json";
      } else {
        log_host(qcore::logging::level::warning,
                 "app_id is not valid UTF-8; window state will not be saved",
                 {{"app_id", instance->options_.app_id}});
      }
    } else {
      char buffer[96];
      std::snprintf(buffer, sizeof(buffer),
                    "SHGetKnownFolderPath failed (HRESULT 0x%08X)",
                    static_cast<unsigned int>(folder_hr));
      log_host(qcore::logging::level::warning,
               "local app-data folder could not be resolved; window state "
               "will not be saved",
               {{"error", buffer}});
    }
  }
  // REG-198: provision the window-state directory here, at start, so neither
  // the teardown save nor the teardown record has to. The directory is made
  // and secured under a temporary sibling name and renamed into place
  // (provision_state_directory), so the final path never holds a directory
  // that is not secured: a failure at any step leaves nothing there, and the
  // next run sees a missing directory and tries again instead of trusting a
  // leftover. Only what this call made is removed, with a non-recursive
  // remove. A directory that already exists, however it got there, is never
  // passed to secure_data_directory (which walks everything under it). A
  // junction or symlink on the path is rejected, as secure_data_directory
  // rejected it before.
  // Not fail-closed, unlike the WebView2 folder: the state is window geometry.
  // On failure startup continues with window-state persistence OFF for this
  // run: state_file is cleared before window::create reads it and before any
  // save or teardown-record path is derived, and nothing later re-derives it,
  // so there is no fallback path to a default. The two cached paths built right after this block (REG-197) are made from the options as they stand after the reset, so persistence off means both are null. The cost: no teardown record is
  // written for the run, and a record left by an earlier run is not consumed
  // (take_teardown_failure_record needs the path) until a run that has one.
  if (instance->options_.window.state_file.has_value() &&
      !instance->options_.window.state_file->parent_path().empty()) {
    const std::filesystem::path state_dir =
        instance->options_.window.state_file->parent_path();
    const detail::provision_result provisioned =
        detail::provision_state_directory(
            state_dir,
            [](const std::filesystem::path& directory) {
              return qcore::security::secure_data_directory(directory);
            },
            detail::provisioning_token());
    if (provisioned.outcome != detail::provision_outcome::already_present &&
        provisioned.outcome !=
            detail::provision_outcome::created_and_secured) {
      log_host(qcore::logging::level::warning,
               "failed to provision the window-state directory; window "
               "state will not be saved",
               {{"path", detail::path_to_utf8(state_dir)
                             .value_or("<unrepresentable path>")},
                {"outcome", detail::provision_outcome_name(
                                provisioned.outcome)},
                {"code", std::to_string(provisioned.code)},
                {"temporary_left",
                 provisioned.temporary_left ? "true" : "false"}});
      instance->options_.window.state_file.reset();
    } else if (provisioned.outcome ==
                   detail::provision_outcome::already_present &&
               detail::should_check_state_directory(state_file_explicit)) {
      // An existing DERIVED directory is accepted as it is, never modified;
      // nothing repairs it now, so it must be verifiably private or the run
      // goes without window-state persistence. Read-only, start-up only,
      // before either path cache is built. An explicit embedder path is not
      // checked: its permissions are the embedder's policy.
      const detail::directory_policy_verdict verdict =
          detail::check_existing_state_directory(state_dir);
      if (!detail::persistence_allowed(state_file_explicit, verdict)) {
        log_host(qcore::logging::level::warning,
                 "the existing window-state directory is not verifiably "
                 "private; window geometry and the teardown record are "
                 "disabled for this run until its permissions can be "
                 "verified. The host does not change the directory",
                 {{"path", detail::path_to_utf8(state_dir)
                               .value_or("<unrepresentable path>")},
                  {"verdict",
                   detail::directory_policy_verdict_name(verdict)}});
        instance->options_.window.state_file.reset();
      }
    }
  }
  // REG-197: freeze the watchdog's record path and the state-save path from
  // the finished options. This line is AFTER the REG-198 provisioning above,
  // which may reset window.state_file, so neither cached path can describe a
  // state file that was cleared; it is the only place they are built and
  // nothing below changes options_.window.state_file, so they cannot disagree
  // with the configuration they describe. A host that fails create() before
  // this line has both null: its watchdog still terminates, it just writes no
  // record and saves nothing.
  instance->teardown_record_path_ =
      make_teardown_record_path(instance->options_);
  instance->window_state_path_ = make_window_state_path(instance->options_);
  // Bridge logging: attach the process-wide logger BEFORE registering any
  // handler, so bridge rejections are logged (type+id+size only, never
  // payload contents). Assignment, not a member initializer: host.hpp may
  // only gain exit_code_/com_initialized_ in this step.
  instance->bridge_ = bridge(&qcore::logging::logger::instance());
  // Recovery budget logging (v0.2.1): attach the process-wide logger
  // so every recovery state transition logs its budget counts. Same
  // assignment pattern as the bridge above; default options otherwise
  // (30 s stability gate, steady_clock).
  {
    recovery_options recovery_opts;
    recovery_opts.max_failures = instance->options_.max_renderer_failures;
    recovery_opts.window_seconds =
        instance->options_.renderer_failure_window_seconds;
    recovery_opts.logger = &qcore::logging::logger::instance();
    // HOST-10: checked construction — invalid recovery options
    // fail startup with the validation error.
    auto recovery_created = recovery::create(std::move(recovery_opts));
    if (!recovery_created.has_value()) {
      return qcore::result<std::unique_ptr<host>>::err(
          recovery_created.error());
    }
    instance->recovery_ = std::move(recovery_created).take_value();
  }
  // `self` is the heap address of the host: stable for the host's whole
  // life (the caller owns it through unique_ptr<host> and never moves
  // the object itself), so every callback below may capture it.
  host* self = instance.get();

  // --- Window ------------------------------------------------------------
  log_host(qcore::logging::level::info, "window creation starting");
  auto created_window = window::create(instance->options_.window);
  log_host(qcore::logging::level::info, "window created by host");
  if (!created_window.has_value()) {
    log_host(qcore::logging::level::fatal, "window creation failed",
             {{"error", created_window.error().message}});
    return qcore::result<std::unique_ptr<host>>::err(
        created_window.error());
  }
  // The unique_ptr moves out of the result (take_value(), Wave 1) and the
  // host owns it from here on. A null inside an ok() result would be a
  // factory bug — fail closed instead of dereferencing it below.
  instance->window_ = std::move(created_window).take_value();
  if (instance->window_ == nullptr) {
    log_host(qcore::logging::level::fatal,
             "window creation returned a null window");
    return qcore::result<std::unique_ptr<host>>::err(host_error(
        qcore::errors::kInternal, "window::create returned null"));
  }

  // Publish the HWND snapshot under window_handle_mutex_ for
  // cross-thread shutdown marshaling (see request_shutdown() and
  // release_window()). Cleared under the same lock on release.
  {
    std::lock_guard<std::mutex> lock(instance->window_handle_mutex_);
    instance->window_handle_ = instance->window_->native_handle();
  }

  // Close requested (close button / Alt+F4 / WM_CLOSE): start the safe
  // shutdown. The result is logged, not propagated — the callback is void.
  instance->window_->set_close_requested_callback([self] {
    const qcore::result<void> shutdown = self->request_shutdown();
    if (!shutdown.has_value()) {
      log_host(qcore::logging::level::error,
               "shutdown requested by window close failed",
               {{"error", shutdown.error().message}});
    }
  });
  // End of session (Windows restart/shutdown, WM_ENDSESSION with wParam
  // TRUE — Wave 3, item 7b): synchronous cleanup only, via
  // on_end_session() below. The window only invokes this when the
  // session really is ending; a cancelled end never reaches it.
  instance->window_->set_end_session_callback([self] {
    self->on_end_session();
  });
  // The webview does not exist yet, so the resize/visibility/focus
  // callbacks call through the host's webview_ member, guarded for null
  // — a resize can arrive before the adapter exists (e.g. WM_SIZE during
  // creation).
  instance->window_->set_webview_resize_callback(
      [self](int x, int y, int width, int height) {
        if (self->webview_ == nullptr) {
          return;
        }
        const qcore::result<void> resized =
            self->webview_->resize(webview_bounds{x, y, width, height});
        if (!resized.has_value()) {
          log_host(qcore::logging::level::warning, "webview resize failed",
                   {{"error", resized.error().message}});
        }
      });
  instance->window_->set_webview_visibility_callback([self](bool visible) {
    if (self->webview_ == nullptr) {
      return;
    }
    const qcore::result<void> shown = self->webview_->set_visible(visible);
    if (!shown.has_value()) {
      log_host(qcore::logging::level::warning,
               "webview visibility change failed",
               {{"error", shown.error().message}});
    }
  });
  instance->window_->set_webview_focus_callback([self] {
    if (self->webview_ == nullptr) {
      return;
    }
    const qcore::result<void> focused = self->webview_->focus();
    if (!focused.has_value()) {
      log_host(qcore::logging::level::warning, "webview focus failed",
               {{"error", focused.error().message}});
    }
  });
  // Memory sampling (WM_TIMER, every 5 s — the window owns the timer and
  // calls this callback). A sampling failure is a warning, not fatal:
  // the app keeps running without that sample.
  instance->window_->set_app_message_callback(
      [self](std::uint32_t id) {
        if (id == kDegradationAppMessage) {
          self->deliver_degradations();
        } else if (id == kFirstFrameAppMessage) {
          try {
            self->deliver_first_frame();
          } catch (...) {
            self->reset_first_frame();
            detail::log_best_effort_noexcept([] {
              log_host(qcore::logging::level::warning, "first-frame publication failed");
            });
          }
        } else if (id == kFirstFramePickerAppMessage) {
          self->show_first_frame_picker();
        } else if (id == kShutdownAppMessage) {
          if (self->first_frame_ && self->first_frame_->picker_open) {
            self->first_frame_->shutdown_deferred = true;
            return;
          }
          if (self->degradation_delivery_active_) {
            // N-01: this dispatch came from the modal box's
            // nested loop inside on_degraded. Running the
            // teardown here would reset window_ under the
            // callback, WndProc and box-owner frames still on
            // the stack. Record the request and return;
            // deliver_degradations() re-posts this message once
            // the callback has returned.
            self->shutdown_requested_.store(true,
                                            std::memory_order_release);
            log_host(qcore::logging::level::info,
                     "shutdown deferred until degradation delivery "
                     "returns");
            return;
          }
          // D-08: teardown runs here, in the message loop, after
          // the requesting handler has returned.
          const qcore::result<void> shutdown = self->perform_shutdown();
          if (!shutdown.has_value()) {
            log_host(qcore::logging::level::error,
                     "posted shutdown teardown failed",
                     {{"error", shutdown.error().message}});
          }
        }
#ifdef QASSIMZ_TESTING
        else if (id == kTestMessageAppMessage) {
          std::string msg;
          {
            const std::lock_guard<std::mutex> lock(host_test_state_mutex());
            const auto it = host_test_states().find(self);
            if (it != host_test_states().end()) {
              msg = it->second.pending_test_message;
            }
          }
          self->handle_web_message(msg);
        } else if (id == kTestActionAppMessage) {
          std::function<void()> action;
          {
            const std::lock_guard<std::mutex> lock(host_test_state_mutex());
            const auto it = host_test_states().find(self);
            if (it != host_test_states().end()) {
              action = std::move(it->second.pending_test_action);
            }
          }
          if (action) {
            action();
          }
        }
#endif
      });
  instance->window_->set_timer_id_callback([self](std::uintptr_t timer_id) {
    if (timer_id == kActivationTimerId) {
      self->poll_activation();
      return;
    }
    if (timer_id == kStartupDeadlineTimerId) {
      // ORDER D: the startup chain overran its deadline. The adapter
      // names the stalled hop and fails through on_startup_failed,
      // which routes to kExitStartupFailure like any startup failure.
      KillTimer(static_cast<HWND>(self->window_->native_handle()),
                kStartupDeadlineTimerId);
      if (self->webview_ != nullptr) {
        self->webview_->fail_startup_deadline();
      }
      return;
    }
    if (timer_id != kMemoryTimerId) {
      return;
    }
    // Worker-state poll (Phase 06 Step 2) runs first and
    // unconditionally: a memory-sampling failure below must not
    // skip a worker state change.
    self->poll_worker_status();
    self->deliver_first_frame();
    self->poll_storage_status();
    const qcore::result<diagnostics_snapshot> sampled =
        sample_diagnostics(self->recovery_);
    if (!sampled.has_value()) {
      log_host(qcore::logging::level::warning, "memory sampling failed",
               {{"error", sampled.error().message}});
      return;
    }
    const std::uint64_t working_set =
        sampled.value().memory.working_set_bytes;
    if (working_set <= self->options_.memory_warning_bytes) {
      return;
    }
    log_host(qcore::logging::level::warning,
             "working set above the memory warning threshold",
             {{"working_set_bytes", std::to_string(working_set)},
              {"threshold_bytes",
               std::to_string(self->options_.memory_warning_bytes)}});
    if (self->webview_ == nullptr) {
      return;
    }
    const std::string event = self->bridge_.make_event(
        "host.event.memory_warning",
        json_value::object({{"working_set_bytes",
                             json_value::unsigned_integer(working_set)}}));
    const qcore::result<void> posted = self->webview_->post_message(event);
    if (!posted.has_value()) {
      log_host(qcore::logging::level::warning,
               "failed to post memory_warning event",
               {{"error", posted.error().message}});
    }
  });

  // --- UI folder -----------------------------------------------------------
  // Resolved from the executable path, never the working directory
  // (amendment 3). The host refuses to start when ui/index.html is
  // missing or unreadable (kExitStartupFailure); end-to-end launch is
  // proven in Steps 5/6, not here.
  const qcore::result<std::filesystem::path> ui_folder =
      resolve_ui_folder();
  if (!ui_folder.has_value()) {
    log_host(qcore::logging::level::fatal,
             "failed to resolve the ui folder",
             {{"error", ui_folder.error().message}});
    return qcore::result<std::unique_ptr<host>>::err(ui_folder.error());
  }
  const std::filesystem::path index_path = ui_folder.value() / "index.html";
  // Wave 3, item 5: paths are rendered to UTF-8 for logs/errors through
  // detail::path_to_utf8 — the narrow-string accessor would return the
  // ANSI code-page form on Windows and mangle a non-ASCII ui folder name.
  const std::string index_path_text =
      detail::path_to_utf8(index_path).value_or("<unrepresentable path>");
  std::error_code fs_error;
  if (!std::filesystem::is_regular_file(index_path, fs_error) || fs_error) {
    log_host(qcore::logging::level::fatal, "ui/index.html is missing",
             {{"path", index_path_text}});
    return qcore::result<std::unique_ptr<host>>::err(host_error(
        qcore::errors::kNotFound,
        "ui/index.html is missing: " + index_path_text));
  }
  {
    std::ifstream probe(index_path, std::ios::binary);
    if (!probe) {
      log_host(qcore::logging::level::fatal,
               "ui/index.html is not readable",
               {{"path", index_path_text}});
      return qcore::result<std::unique_ptr<host>>::err(host_error(
          qcore::errors::kIoError,
          "ui/index.html is not readable: " + index_path_text));
    }
  }

  // --- Isolated user-data folder -------------------------------------------
  // Precedence (Wave 2, item 4, host.hpp):
  //   1. An EXPLICIT webview.user_data_folder in the options is used
  //      as-is (the app layer's override; app_id is not consulted).
  //   2. Otherwise it is derived from app_id:
  //      %LOCALAPPDATA%\<app_id>\host\WebView2 (§7 rule 13). With
  //      app_id "QASSIMZ.Host" this is
  //      %LOCALAPPDATA%\QASSIMZ.Host\host\WebView2 (Step 4 — this
  //      supersedes the §10 Q2 "QASSIMZ" path per the user's
  //      clarification); any other app_id gets its own isolated folder with
  //      no hardcoded name. Created by the host, never auto-wiped.
  std::filesystem::path user_data_folder;
  if (!instance->options_.webview.user_data_folder.empty()) {
    user_data_folder = instance->options_.webview.user_data_folder;
  } else {
    wil::unique_cotaskmem_string local_app_data;
    const HRESULT folder_hr = SHGetKnownFolderPath(
        FOLDERID_LocalAppData, 0, nullptr, local_app_data.put());
    if (FAILED(folder_hr) || local_app_data.get() == nullptr) {
      char buffer[96];
      std::snprintf(buffer, sizeof(buffer),
                    "SHGetKnownFolderPath failed (HRESULT 0x%08X)",
                    static_cast<unsigned int>(folder_hr));
      log_host(qcore::logging::level::fatal,
               "failed to resolve the local app-data folder",
               {{"error", buffer}});
      return qcore::result<std::unique_ptr<host>>::err(
          host_error(qcore::errors::kInternal, buffer));
    }
    // Wave 3, item 5: the known-folder path stays wide end to end
    // (SHGetKnownFolderPath -> path from the wchar_t* — no conversion),
    // and the app_id segment goes through detail::utf8_to_path (a UTF-8
    // std::string must never be appended to a path directly). The
    // app_id was already proven valid UTF-8 above, so this cannot fail
    // in practice — the result is still checked, fail closed.
    const qcore::result<std::filesystem::path> app_id_path =
        detail::utf8_to_path(instance->options_.app_id);
    if (!app_id_path.has_value()) {
      log_host(qcore::logging::level::fatal,
               "app_id is not valid UTF-8",
               {{"app_id", instance->options_.app_id}});
      return qcore::result<std::unique_ptr<host>>::err(host_error(
          qcore::errors::kInvalidArgument,
          "app_id is not valid UTF-8: '" + instance->options_.app_id +
              "'"));
    }
    user_data_folder =
        std::filesystem::path(local_app_data.get()) /
        app_id_path.value() / "host" / "WebView2";
  }
  // Wave 3, item 5: UTF-8 rendering for the log/error below (see the
  // index_path note above — never the narrow-string accessor on
  // Windows).
  const std::string user_data_folder_text =
      detail::path_to_utf8(user_data_folder)
          .value_or("<unrepresentable path>");
  const qcore::result<void> dir_secured =
      qcore::security::secure_data_directory(user_data_folder);
  if (!dir_secured.has_value()) {
    const std::string err_text = dir_secured.error().to_string();
    log_host(qcore::logging::level::fatal,
             "failed to create or secure the WebView2 user-data folder",
             {{"path", user_data_folder_text}, {"error", err_text}});
    return qcore::result<std::unique_ptr<host>>::err(host_error(
        qcore::errors::kIoError,
        "failed to create or secure the WebView2 user-data folder '" +
            user_data_folder_text + "': " + err_text));
  }

  // --- WebView2 adapter ------------------------------------------------------
  // The virtual host is an OVERRIDABLE DEFAULT (Wave 2, item 4): the
  // caller-supplied allowed_host is used as-is; only an empty one is
  // filled in with kDefaultAllowedHost ("app.qassimz.local",
  // security.hpp). The old code overwrote it unconditionally — that was
  // the second hardcoded copy, and it made the option a lie. DevTools
  // are enabled in Debug only (§10 Q3). The ui/user-data folders are
  // the ones resolved above.
  if (instance->options_.webview.security.allowed_host.empty()) {
    instance->options_.webview.security.allowed_host =
        std::string(kDefaultAllowedHost);
  }
#ifndef NDEBUG
  instance->options_.webview.security.devtools_enabled = true;
#else
  instance->options_.webview.security.devtools_enabled = false;
#endif
  instance->options_.webview.ui_folder = ui_folder.value();
  instance->options_.webview.user_data_folder = user_data_folder;

  webview_options adapter_options = instance->options_.webview;
  if (instance->options_.enable_first_frame) {
    instance->first_frame_ = std::make_unique<detail::first_frame_host_state>();
    adapter_options.lookup_frame_result = [self](std::string_view url_path) {
      const auto found = self->first_frame_->store.find(
          url_path, detail::first_frame_result_store::clock::now());
      return found ? found->png : nullptr;
    };
    adapter_options.on_top_level_navigation = [self] { self->reset_first_frame(); };
  }
  adapter_options.startup_deadline = instance->options_.startup_deadline;
  adapter_options.stall_environment_for_test =
      instance->options_.stall_environment_for_test;
  // on_ready: first content ready (or the fallback path — the adapter
  // invokes this ONCE, even when the first navigation fails, so the
  // window is never left hidden). Shows the window (Zero White Flash)
  // and moves the lifecycle to running. It normally fires while the
  // lifecycle is `starting` (run() has begun); if it fires before run()
  // — e.g. a caller pumps messages between create() and run() — the
  // lifecycle is still `created`, so take the two legal steps
  // created->starting->running instead; run() tolerates an
  // already-running lifecycle.
  adapter_options.on_ready = [self] {
    if (self->webview_ != nullptr) {
      self->settled_startup_progress_ =
          self->webview_->startup_progress_snapshot();
    }
    if (self->window_ != nullptr) {
      KillTimer(static_cast<HWND>(self->window_->native_handle()),
                kStartupDeadlineTimerId);
    }
    if (self->lifecycle_.state() == lifecycle_state::created) {
      const qcore::result<void> to_starting =
          self->lifecycle_.transition(lifecycle_state::starting);
      if (!to_starting.has_value()) {
        log_host(qcore::logging::level::error,
                 "on_ready: lifecycle transition to starting failed",
                 {{"error", to_starting.error().message}});
      }
    }
    if (self->lifecycle_.state() == lifecycle_state::starting) {
      // Shutdown latch: a shutdown requested during startup wins over
      // readiness. Abort startup (starting->failed, HOST-09) and post
      // WM_QUIT instead of moving to `running` — the queued WM_CLOSE
      // may still be waiting behind startup work, and entering
      // `running` would route the shutdown through the full WebView2
      // teardown instead of the bounded startup-abort path (#142).
      if (self->shutdown_requested_.load(std::memory_order_acquire)) {
        const qcore::result<void> to_failed =
            self->lifecycle_.transition(lifecycle_state::failed);
        if (!to_failed.has_value()) {
          log_host(qcore::logging::level::error,
                   "on_ready: lifecycle transition to failed failed",
                   {{"error", to_failed.error().message}});
        }
        self->exit_code_ = kExitClean;
        PostQuitMessage(self->exit_code_);
        return;
      }
      const qcore::result<void> to_running =
          self->lifecycle_.transition(lifecycle_state::running);
      if (!to_running.has_value()) {
        log_host(qcore::logging::level::error,
                 "on_ready: lifecycle transition to running failed",
                 {{"error", to_running.error().message}});
      } else {
        log_host(qcore::logging::level::info, "host is running");
        // Phase 06 Step 1: the UI learns the storage state (incl.
        // degraded mode) as soon as the host is running — degraded
        // storage is visible state, never a silent fallback.
        self->emit_storage_status();
        // Phase 06 Step 2: same for the worker state; later
        // changes arrive through the memory-timer poll.
        self->emit_worker_status();
      }
    } else {
      log_host(qcore::logging::level::warning,
               "on_ready fired while the lifecycle was not starting",
               {{"state",
                 std::string(
                     lifecycle_state_name(self->lifecycle_.state()))}});
    }
    // HOST-06: only show the window when the host actually
    // reached `running`. A late on_ready after a shutdown during
    // startup (lifecycle `failed`, HOST-09) must not resurrect a
    // window the user already closed.
    if (self->lifecycle_.state() == lifecycle_state::running &&
        self->window_ != nullptr) {
      self->window_->show();
    }
  };
  // on_startup_failed: the async startup chain failed (environment or
  // controller creation). The host DEGRADES: it records the failure, keeps
  // the message loop running and stays usable, because a slow or broken web
  // layer must never be able to stop the editor from opening.
  //
  // Lifecycle bookkeeping: `starting` -> `degraded` and `created` ->
  // `degraded` are both legal (a failure can arrive before run() or during
  // startup). A failure after readiness (`running`) is a different thing —
  // the web layer came up and then broke — and is handled by the recovery
  // machine, not here; the guard below records it and leaves the state alone.
  // The deadline timer is killed either way: it exists to catch a hang, and
  // the hang has been named.
  //
  // Nothing here posts WM_QUIT. The only startup failure that still ends the
  // process is one that leaves no window to show a message in, which is
  // handled in create().
  adapter_options.on_startup_failed = [self](const qcore::error& error) {
    if (self->webview_ != nullptr) {
      self->settled_startup_progress_ =
          self->webview_->startup_progress_snapshot();
    }
    if (self->window_ != nullptr) {
      KillTimer(static_cast<HWND>(self->window_->native_handle()),
                kStartupDeadlineTimerId);
    }
    self->startup_failure_message_ = error.message;
    log_host(qcore::logging::level::error,
             "WebView2 startup failed; the host continues degraded",
             {{"error", error.message},
              {"code", std::to_string(error.code)},
              {"would_be_exit_code",
               std::to_string(exit_code_for_startup_error(error))}});
    if (self->window_ != nullptr) {
      // The native start screen replaces the web surface. The window keeps
      // its message loop and its other timers: the host is degraded, not
      // stopping.
      self->window_->set_placeholder_text(
          error.code == kErrorWebView2RuntimeMissing ? kDegradedRuntimeMissingText
                                                    : kDegradedStartScreenText);
      InvalidateRect(
          static_cast<HWND>(self->window_->native_handle()), nullptr, TRUE);
    }
    switch (self->lifecycle_.state()) {
      case lifecycle_state::created:
      case lifecycle_state::starting: {
        const qcore::result<void> to_degraded =
            self->lifecycle_.transition(lifecycle_state::degraded);
        if (!to_degraded.has_value()) {
          log_host(qcore::logging::level::error,
                   "on_startup_failed: lifecycle transition to degraded "
                   "failed",
                   {{"error", to_degraded.error().message}});
        }
        break;
      }
      default:
        // running / degraded / shutting_down / stopped: the state already
        // says what happened (or the host is tearing down). The failure is
        // recorded above either way.
        break;
    }
  };

  auto made_webview = make_webview(adapter_options);
  if (!made_webview.has_value()) {
    log_host(qcore::logging::level::fatal, "webview adapter creation failed",
             {{"error", made_webview.error().message}});
    return qcore::result<std::unique_ptr<host>>::err(made_webview.error());
  }
  // make_webview cannot fail in practice (it only constructs the
  // adapter), but the result must still be checked. The unique_ptr moves
  // out of the result (take_value(), Wave 1) and the host owns it from
  // here on; a null inside an ok() result fails closed, as for the window.
  instance->webview_ = std::move(made_webview).take_value();
  if (instance->webview_ == nullptr) {
    log_host(qcore::logging::level::fatal,
             "webview adapter creation returned a null adapter");
    return qcore::result<std::unique_ptr<host>>::err(host_error(
        qcore::errors::kInternal, "make_webview returned null"));
  }

  // Adapter callbacks: set before create() starts the async chain, so no
  // message, failure, or navigation decision can arrive unwired.
  instance->webview_->set_message_callback([self](const std::string& raw) {
    self->handle_web_message(raw);
  });
  instance->webview_->set_process_failed_callback(
      [self](process_failure_kind kind) {
        self->reset_first_frame();
        const recovery_action action =
            self->recovery_.on_process_failed(kind);
        const std::string kind_name = process_failure_kind_name(kind);
        switch (action) {
          case recovery_action::reload: {
            log_host(qcore::logging::level::warning,
                     "renderer process failed; reloading the UI",
                     {{"kind", kind_name}});
            if (self->webview_ == nullptr) {
              return;
            }
            const qcore::result<void> reloaded = self->webview_->reload();
            if (!reloaded.has_value()) {
              // The FSM stays `recovering`; a reload that crashes again
              // surfaces as another ProcessFailed event which re-enters
              // it. No on_recovered() — the reload was not issued.
              log_host(qcore::logging::level::error,
                       "renderer reload failed",
                       {{"kind", kind_name},
                        {"error", reloaded.error().message}});
              return;
            }
            // The reload was issued successfully: count the recovery
            // now. The adapter's on_ready fires only once, so there is
            // no per-navigation signal to wait for; a reload that
            // crashes again surfaces as another ProcessFailed event
            // which re-enters the FSM. If operational tests prove this
            // optimistic timing wrong, it is a one-line change to defer
            // on_recovered() to an observed navigation success.
            self->recovery_.on_recovered();
            log_host(qcore::logging::level::info, "renderer recovered",
                     {{"kind", kind_name},
                      {"attempt",
                       std::to_string(self->recovery_.recovery_count())}});
            if (self->webview_ == nullptr) {
              return;
            }
            const std::string event = self->bridge_.make_event(
                "host.event.recovered",
                json_value::object(
                    {{"attempt", json_value::unsigned_integer(
                                     self->recovery_.recovery_count())}}));
            const qcore::result<void> posted =
                self->webview_->post_message(event);
            if (!posted.has_value()) {
              log_host(qcore::logging::level::warning,
                       "failed to post recovered event",
                       {{"error", posted.error().message}});
            }
            return;
          }
          case recovery_action::show_fallback: {
            log_host(qcore::logging::level::warning,
                     "renderer failure budget exhausted; showing the "
                     "fallback page",
                     {{"kind", kind_name}});
            if (self->webview_ == nullptr) {
              return;
            }
            // The adapter checks the fallback file exists; if not, it
            // logs and shows the window (Step 3 state). The fallback
            // URL is derived from the policy's allowed_host (see the
            // kDebugCrashUrl comment at file scope), so an overridden
            // host moves it.
            const std::string fallback_url =
                "https://" +
                self->options_.webview.security.allowed_host +
                "/fallback.html";
            const qcore::result<void> shown =
                self->webview_->navigate_to(fallback_url);
            if (!shown.has_value()) {
              log_host(qcore::logging::level::error,
                       "failed to navigate to the fallback page",
                       {{"kind", kind_name},
                        {"error", shown.error().message}});
            }
            return;
          }
          case recovery_action::shutdown: {
            log_host(qcore::logging::level::fatal,
                     "browser process failed; shutting down",
                     {{"kind", kind_name}});
            self->exit_code_ = kExitBrowserFailure;
            const qcore::result<void> shutdown = self->request_shutdown();
            if (!shutdown.has_value()) {
              log_host(qcore::logging::level::error,
                       "shutdown after browser-process failure failed",
                       {{"error", shutdown.error().message}});
            }
            return;
          }
          case recovery_action::none: {
            // gpu/utility/unknown: no reload — the renderer keeps
            // running. Counted in diagnostics (other_failures()).
            log_host(qcore::logging::level::warning,
                     "non-renderer process failed; continuing without a "
                     "reload",
                     {{"kind", kind_name}});
            return;
          }
        }
      });
  instance->webview_->set_navigation_callback(
      [self](const std::string& url) {
        // The security predicate, not a re-implementation. The policy
        // here is the same one handed to the adapter above.
        return is_navigation_allowed(self->options_.webview.security, url);
      });

  // --- Bridge handlers -------------------------------------------------------
  // Builtins first, live handlers after. A registration failure is a
  // startup failure — the host never runs with a half-wired bridge.
  // Payload validation lives in the bridge's step-6 validators (Wave 2
  // item 3), NOT in the handler bodies: a validator failure is code
  // "bad_payload" and the handler never runs. The bodies below can
  // therefore read the validated fields directly (as_boolean() asserts
  // the kind in debug builds — the validator already proved it).
  const qcore::result<void> builtins =
      instance->bridge_.register_builtin_handlers();
  if (!builtins.has_value()) {
    log_host(qcore::logging::level::fatal,
             "failed to register the builtin bridge handlers",
             {{"error", builtins.error().message}});
    return qcore::result<std::unique_ptr<host>>::err(builtins.error());
  }
  const qcore::result<void> shutdown_handler =
      instance->bridge_.register_handler(
          "host.shutdown",
          [self](const json_value& /*payload*/) {
            // Validated by validate_confirm_true: {"confirm": true}.
            const qcore::result<void> shutdown = self->request_shutdown();
            if (!shutdown.has_value()) {
              return qcore::result<json_value>::err(shutdown.error());
            }
            return qcore::result<json_value>::ok(json_value::object(
                {{"shutting_down", json_value::boolean(true)}}));
          },
          validate_confirm_true);
  if (!shutdown_handler.has_value()) {
    log_host(qcore::logging::level::fatal,
             "failed to register the host.shutdown handler",
             {{"error", shutdown_handler.error().message}});
    return qcore::result<std::unique_ptr<host>>::err(shutdown_handler.error());
  }
  const qcore::result<void> reload_handler =
      instance->bridge_.register_handler(
          "host.reload_ui",
          [self](const json_value& /*payload*/) {
            // Validated by validate_empty_payload: {}.
            if (self->webview_ == nullptr) {
              return qcore::result<json_value>::err(host_error(
                  qcore::errors::kInternal, "webview is not created"));
            }
            // Local UI only — never a process restart. The fallback
            // page's Restart button uses this path, so navigate back to
            // the mapped home URL rather than reloading the fallback page.
            const qcore::result<void> reloaded =
                self->webview_->navigate_home();
            if (!reloaded.has_value()) {
              return qcore::result<json_value>::err(reloaded.error());
            }
            self->recovery_.on_recovered();
            return qcore::result<json_value>::ok(json_value::object(
                {{"reloaded", json_value::boolean(true)}}));
          },
          validate_empty_payload);
  if (!reload_handler.has_value()) {
    log_host(qcore::logging::level::fatal,
             "failed to register the host.reload_ui handler",
             {{"error", reload_handler.error().message}});
    return qcore::result<std::unique_ptr<host>>::err(reload_handler.error());
  }
  const qcore::result<void> fullscreen_handler =
      instance->bridge_.register_handler(
          "host.set_fullscreen",
          [self](const json_value& payload) {
            // Validated by validate_fullscreen_payload: exactly
            // {"fullscreen": <bool>} — the field is present and boolean.
            const bool fullscreen =
                payload.find("fullscreen")->as_boolean();
            if (self->window_ == nullptr) {
              return qcore::result<json_value>::err(host_error(
                  qcore::errors::kInternal, "window is not created"));
            }
            const qcore::result<void> set =
                self->window_->set_fullscreen(fullscreen);
            if (!set.has_value()) {
              return qcore::result<json_value>::err(set.error());
            }
            return qcore::result<json_value>::ok(json_value::object(
                {{"fullscreen",
                  json_value::boolean(self->window_->is_fullscreen())}}));
          },
          validate_fullscreen_payload);
  if (!fullscreen_handler.has_value()) {
    log_host(qcore::logging::level::fatal,
             "failed to register the host.set_fullscreen handler",
             {{"error", fullscreen_handler.error().message}});
    return qcore::result<std::unique_ptr<host>>::err(fullscreen_handler.error());
  }
#ifndef NDEBUG
  // Debug-only: in Release this type stays unregistered, so the bridge
  // answers unknown_type (plan §6.3).
  const qcore::result<void> crash_handler =
      instance->bridge_.register_handler(
          "host.debug_crash_renderer",
          [self](const json_value& /*payload*/) {
            // Validated by validate_empty_payload: {}.
            if (self->webview_ == nullptr) {
              return qcore::result<json_value>::err(host_error(
                  qcore::errors::kInternal, "webview is not created"));
            }
            // chrome://crash is allowed by the navigation policy in
            // Debug builds only; in Release the type is unregistered.
            const qcore::result<void> crashed =
                self->webview_->navigate_to(kDebugCrashUrl);
            if (!crashed.has_value()) {
              return qcore::result<json_value>::err(crashed.error());
            }
            // The plan does not specify a result for this type;
            // {"crashed": true} mirrors the {"reloaded": true} /
            // {"shutting_down": true} shape of the other host.* handlers.
            return qcore::result<json_value>::ok(json_value::object(
                {{"crashed", json_value::boolean(true)}}));
          },
          validate_empty_payload);
  if (!crash_handler.has_value()) {
    log_host(qcore::logging::level::fatal,
             "failed to register the host.debug_crash_renderer handler",
             {{"error", crash_handler.error().message}});
    return qcore::result<std::unique_ptr<host>>::err(crash_handler.error());
  }
#endif

  // --- Start the adapter -----------------------------------------------------
  // create() starts the ASYNC environment chain and returns ok once
  // started; it never blocks the UI thread. Readiness arrives via
  // on_ready, failure via on_startup_failed.
  log_host(qcore::logging::level::info, "webview creation starting");
  const qcore::result<void> started =
      instance->webview_->create(instance->window_->native_handle());
  if (!started.has_value()) {
    // A synchronous kErrorWebView2RuntimeMissing /
    // kErrorWebView2RuntimeTooOld here means the Runtime is missing
    // or below the floor: preserve the error code — the caller maps
    // it through exit_code_for_startup_error (host.hpp). Any other
    // failure is a startup failure (kExitStartupFailure).
    log_host(qcore::logging::level::fatal, "webview creation failed",
             {{"error", started.error().message},
              {"code", std::to_string(started.error().code)}});
    return qcore::result<std::unique_ptr<host>>::err(started.error());
  }
  log_host(qcore::logging::level::info, "webview creation started");

  // --- Memory timer ----------------------------------------------------------
  // SetTimer failure is a startup failure: without it the 5 s sampling
  // (§2.2) never runs. The timer is killed in request_shutdown().
  if (SetTimer(static_cast<HWND>(instance->window_->native_handle()),
               kMemoryTimerId, kMemorySampleIntervalMs,
               nullptr) == 0) {
    log_host(qcore::logging::level::fatal,
             "failed to start the memory sampling timer");
    return qcore::result<std::unique_ptr<host>>::err(host_error(
        qcore::errors::kInternal,
        "SetTimer failed while starting memory sampling"));
  }
  if (instance->activation_enabled_) {
    if (SetTimer(static_cast<HWND>(instance->window_->native_handle()),
                 kActivationTimerId, kActivationPollIntervalMs,
                 nullptr) == 0) {
      KillTimer(static_cast<HWND>(instance->window_->native_handle()),
                kMemoryTimerId);
      log_host(qcore::logging::level::fatal,
               "failed to start the activation polling timer");
      return qcore::result<std::unique_ptr<host>>::err(host_error(
          qcore::errors::kInternal,
          "SetTimer failed while starting activation polling"));
    }
  }

  // ORDER D: arm the startup deadline. SetTimer failure is a startup
  // failure for the same reason the memory timer's is: without it a
  // stalled start hangs instead of reporting its cause.
  if (instance->options_.startup_deadline.count() > 0) {
    if (SetTimer(static_cast<HWND>(instance->window_->native_handle()),
                 kStartupDeadlineTimerId,
                 static_cast<unsigned int>(
                     instance->options_.startup_deadline.count()),
                 nullptr) == 0) {
      log_host(qcore::logging::level::fatal,
               "failed to start the startup deadline timer");
      return qcore::result<std::unique_ptr<host>>::err(host_error(
          qcore::errors::kInternal,
          "SetTimer failed while arming the startup deadline"));
    }
  }

  // Success: COM ownership moves to the host (run() releases it), and
  // ownership of the host object moves to the caller in the result's
  // unique_ptr (moved out with take_value(), never released as a raw
  // pointer).
  com.dismiss();
  instance->com_initialized_ = true;
  log_host(qcore::logging::level::info, "host created");
  return qcore::result<std::unique_ptr<host>>::ok(std::move(instance));
}

std::string host::startup_failure_message_for_test() const {
  return startup_failure_message_;
}

startup_progress host::startup_progress_for_test() const {
  if (webview_ == nullptr) {
    return settled_startup_progress_;
  }
  return webview_->startup_progress_snapshot();
}

host::startup_status host::startup_status_snapshot() const {
  startup_status status;
  status.state = lifecycle_.state();
  status.failure_message = startup_failure_message_;
  status.progress = webview_ == nullptr ? settled_startup_progress_
                                        : webview_->startup_progress_snapshot();
  return status;
}

int host::run() {
  // The window and the WebView2 STA belong to the create() thread's
  // message queue; a loop pumped on any other thread would never see
  // their messages (or the WM_QUIT that ends it) and would block
  // forever. Fail loudly instead — the lifecycle is untouched, so the
  // owner thread can still run() correctly afterwards.
  const std::uint32_t owner = owner_thread_id_.load(std::memory_order_acquire);
  if (owner != 0 &&
      static_cast<std::uint32_t>(GetCurrentThreadId()) != owner) {
    log_host(qcore::logging::level::error,
             "host::run called from a thread other than the create() "
             "thread; the message loop must run on the UI thread");
    return kExitStartupFailure;
  }
  int exit_code = kExitStartupFailure;
  bool should_run_loop = false;
  if (window_ == nullptr) {
    log_host(qcore::logging::level::error,
             "host::run called with no window");
  } else if (lifecycle_.state() == lifecycle_state::running ||
             lifecycle_.state() == lifecycle_state::degraded) {
    // Already running or already degraded: startup settled before run() was
    // called (on_ready or on_startup_failed fired first) — enter the loop
    // directly. A degraded host runs its loop exactly like a healthy one;
    // that is the whole point of degrading instead of exiting.
    log_host(qcore::logging::level::info,
             "host already started; entering the message loop",
             {{"state",
               std::string(lifecycle_state_name(lifecycle_.state()))}});
    should_run_loop = true;
  } else {
    const qcore::result<void> started =
        lifecycle_.transition(lifecycle_state::starting);
    if (!started.has_value()) {
      // run() called twice, or on a host whose lifecycle already left
      // `created`: nothing to run.
      log_host(qcore::logging::level::error,
               "host::run called on a host that is not newly created",
               {{"error", started.error().message},
                {"state",
                 std::string(lifecycle_state_name(lifecycle_.state()))}});
    } else if (lifecycle_.state() == lifecycle_state::failed) {
      // A startup failure was already recorded (on_startup_failed fired
      // before run()): return the pending exit code without entering the
      // loop. (In practice on_startup_failed cannot move `created` to
      // `failed`, so this is defensive — the queued WM_QUIT below ends
      // the loop immediately instead.)
      exit_code = exit_code_;
    } else {
      should_run_loop = true;
    }
  }
  if (should_run_loop) {
    // Shutdown latch at loop entry: a shutdown requested before the
    // loop started (its WM_CLOSE may still be queued behind startup
    // work, or its post may have failed) is honored here, on the UI
    // thread, through the same request_shutdown() paths — starting
    // aborts to failed + WM_QUIT, running tears down. The loop below
    // then returns on the queued WM_QUIT immediately.
    if (shutdown_requested_.load(std::memory_order_acquire)) {
      const qcore::result<void> shutdown = request_shutdown();
      if (!shutdown.has_value()) {
        log_host(qcore::logging::level::error,
                 "shutdown requested before loop entry failed",
                 {{"error", shutdown.error().message}});
      }
    }
    // The loop returns the wParam of the posted WM_QUIT, which
    // request_shutdown() / on_startup_failed() set to the pending exit
    // code. A WM_QUIT posted before the loop started (startup failure)
    // is already queued, so the loop returns immediately.
    exit_code = window_->run_message_loop();
    exit_code_ = exit_code;
  }

  // Worker stop (Phase 06 Step 2): the ordered shutdown is
  // channel -> worker -> webview -> storage. The running path
  // already stopped the worker in its worker_stop teardown step;
  // the startup-abort paths (shutdown during startup, startup
  // failure) reach here with the worker possibly still running,
  // so stop it now, idempotent, bounded, before the webview and
  // storage teardown below.
  //
  // REG-203: one watchdog covers this whole tail, not just the worker stop.
  // On the startup-abort path the webview was never closed, so the reset
  // below is the first Close of a live controller and nothing watched it; a
  // hang there is the "process that never exits" case the watchdog exists to
  // prevent, sitting outside it. The action is the ordered path's action,
  // unchanged. The logger flush at the end stays outside: the logger bounds
  // it at 5 s itself.
  auto clean_shutdown_done = std::make_shared<std::atomic<bool>>(false);
  const std::shared_ptr<const std::filesystem::path> teardown_record_path =
      teardown_record_path_;
  detail::teardown_watchdog watchdog(
      options_.teardown_watchdog_deadline,
      [clean_shutdown_done, teardown_record_path](const char* step) noexcept {
        terminate_after_teardown_failure(
            clean_shutdown_done, teardown_record_path,
            teardown_report{
                .step = step,
                .message =
                    "teardown watchdog fired after the message loop; "
                    "terminating the process",
                .context = "after loop"});
      });
  if (!watchdog.start() && watchdog.arm_failed()) {
    log_host(qcore::logging::level::warning,
             "teardown watchdog could not start (thread creation failed); "
             "the post-loop teardown continues unbounded");
  }
  const auto post_loop_step = [&watchdog](const char* step, auto&& fn) {
    run_teardown_step(watchdog, step, fn);
  };

  post_loop_step("worker_stop_after_loop", [this] {
    if (worker_ == nullptr) {
      return;
    }
    const qcore::result<void> worker_stopped = worker_->stop();
    if (!worker_stopped.has_value()) {
      log_host(qcore::logging::level::warning,
               "worker stop after message loop failed",
               {{"error", worker_stopped.error().message}});
    }
  });

  // HOST-08: destroy the webview (COM objects) BEFORE releasing
  // COM — CoUninitialize with live WebView2 COM pointers still
  // held by webview_ would tear COM down under them.
  post_loop_step("webview_reset_after_loop", [this] { webview_.reset(); });

  // Storage clean-shutdown record (Phase 06 Step 1): after the
  // webview is gone (HOST-08 order preserved), before COM release.
  // A failure is logged and recorded in the runtime state; it never
  // blocks or changes the exit — the next start will honestly see
  // clean_shutdown=0.
  post_loop_step("storage_shutdown_after_loop", [this] {
    if (storage_ == nullptr) {
      return;
    }
    const qcore::result<void> recorded = storage_->shutdown();
    if (!recorded.has_value()) {
      log_host(qcore::logging::level::warning,
               "storage clean-shutdown record failed",
               {{"error", recorded.error().message},
                {"code", std::to_string(recorded.error().code)}});
    }
  });

  // COM release: exactly once, only if create() initialized it. run()
  // owns this — the destructor deliberately does not CoUninitialize.
  post_loop_step("com_uninitialize_after_loop", [this] {
    if (com_initialized_) {
      CoUninitialize();
      com_initialized_ = false;
    }
  });

  clean_shutdown_done->store(true, std::memory_order_release);
  watchdog.finish();
  // Flush the logger; log but ignore the result — a flush timeout must
  // not change the process exit code.
  const qcore::result<void> flushed =
      qcore::logging::logger::instance().flush();
  if (!flushed.has_value()) {
    log_host(qcore::logging::level::warning, "logger flush failed",
             {{"error", flushed.error().message}});
  }
  return exit_code;
}

// WM_ENDSESSION (Wave 3, item 7b): Windows is ending the session
// (restart/shutdown/logoff) and this process is about to be terminated.
// The cleanup sequence, in order:
//   1. Close the WebView2 controller (webview::close() — synchronous
//      Close() + handler removal + COM release; it never waits on the
//      async startup chain, and it is safe to call while startup is
//      still pending: the adapter's closed_ guard makes a late
//      completion a no-op).
//   2. Flush the logger (logger::flush() — the flush API that exists in
//      qcore/logging.hpp; it drains the async file queue, bounded by its
//      documented 5 s timeout, and returns immediately when the queue is
//      empty, which is the normal case. The 5 s bound is the one wait in
//      this handler: it is the logger's own documented bound, not an
//      unbounded block, and skipping the flush would lose the shutdown
//      log lines. A flush failure is logged and ignored — it must not
//      change anything about the session end.)
// Deliberately NOT done here: no lifecycle transition (the process is
// exiting — there is no state machine left to keep consistent), no
// PostQuitMessage (nothing pumps messages anymore), no window
// destruction (the system destroys windows at session end), no timer
// kill (the window dies with the process), no worker stop (Phase 06
// Step 2: the job object's kill-on-close terminates the worker when
// this process dies, and the bounded session-end window is better
// spent flushing logs than on a graceful worker shutdown), and no
// new async work of any kind. Returns void and returns promptly: the window procedure returns
// TRUE immediately after this callback. The window only invokes this
// when WM_ENDSESSION's wParam is TRUE; a FALSE wParam (session end
// cancelled) never reaches it.
void host::on_end_session() {
  log_host(qcore::logging::level::warning,
           "Windows session is ending; closing the webview and flushing "
           "the logs");
  if (webview_ != nullptr) {
    const qcore::result<void> closed = webview_->close();
    if (!closed.has_value()) {
      log_host(qcore::logging::level::warning,
               "webview close failed during session end",
               {{"error", closed.error().message}});
    }
  }
  const qcore::result<void> flushed =
      qcore::logging::logger::instance().flush();
  if (!flushed.has_value()) {
    log_host(qcore::logging::level::warning,
             "logger flush failed during session end",
             {{"error", flushed.error().message}});
  }
}

qcore::result<void> host::request_shutdown() {
#ifndef NDEBUG
  // F-02: this function locks window_handle_mutex_ below; being
  // reached from a WM_DESTROY callback while release_window()
  // holds that mutex across DestroyWindow would deadlock. Trip
  // here in debug builds instead.
  QCORE_VERIFY(!window_destroy_under_mutex_.load(
      std::memory_order_acquire));
#endif
  // Cross-thread marshal: PostQuitMessage below only reaches the
  // calling thread's queue, and the running-path teardown destroys the
  // HWND and closes COM objects — all of it must happen on the UI
  // thread that pumps run()'s loop. Off that thread, post WM_CLOSE to
  // the window instead: the close-requested callback re-enters this
  // function on the UI thread and runs the full sequence there. A
  // failed post means the window is already gone (teardown ran), so
  // the request is satisfied either way.
  const std::uint32_t owner = owner_thread_id_.load(std::memory_order_acquire);
  if (owner != 0 &&
      static_cast<std::uint32_t>(GetCurrentThreadId()) != owner) {
    const lifecycle_state state = lifecycle_.state();
    if (state == lifecycle_state::created ||
        state == lifecycle_state::starting ||
        state == lifecycle_state::running ||
        state == lifecycle_state::degraded) {
      // Latch BEFORE posting: from here on the request is recorded
      // even if the WM_CLOSE is delayed behind startup work or the
      // post fails — on_ready and run() honor the latch on the UI
      // thread (run #142: the posted WM_CLOSE waited out the whole
      // WebView2 startup while the host moved to `running`).
      shutdown_requested_.store(true, std::memory_order_release);
      // D-22: read window_handle_ and post WM_CLOSE under the same
      // lock release_window() holds across clearing window_handle_
      // and destroying the HWND, so a cross-thread shutdown can
      // never post to a destroyed or recycled HWND.
      bool posted_to_window = false;
      {
        std::lock_guard<std::mutex> lock(window_handle_mutex_);
        if (window_handle_ != nullptr) {
          posted_to_window =
              PostMessageW(static_cast<HWND>(window_handle_), WM_CLOSE, 0,
                           0) != 0;
        }
      }
      if (!posted_to_window) {
        // The window is already gone or the post failed. Fall back
        // to posting WM_QUIT straight to the UI thread's queue:
        // run()'s loop exits and run() performs the teardown-side
        // cleanup (webview reset, COM release) on the right thread.
        log_host(qcore::logging::level::warning,
                 "cross-thread shutdown request could not be posted to "
                 "the window; posting WM_QUIT to the UI thread instead");
        if (PostThreadMessageW(owner, WM_QUIT,
                               static_cast<WPARAM>(kExitClean), 0) == 0) {
          log_host(qcore::logging::level::error,
                   "cross-thread shutdown fallback post also failed; "
                   "the shutdown latch remains set for on_ready/run()");
        }
      }
    }
    return qcore::result<void>::ok();
  }
  // UI-thread path: latch first, so a re-entrant on_ready or a second
  // request observes the same recorded intent.
  shutdown_requested_.store(true, std::memory_order_release);
  if (degradation_delivery_active_) {
    // N-01: requested from inside on_degraded (directly, or via
    // the modal box's nested loop dispatching WM_CLOSE). The
    // latch above is the record; do not post the teardown from
    // here — deliver_degradations() posts kShutdownAppMessage
    // as soon as the callback returns, so perform_shutdown()
    // never runs under the callback frame.
    return qcore::result<void>::ok();
  }
  // Idempotent: the close button, Alt+F4, and host.shutdown can all fire.
  // HOST-09: a shutdown requested while `starting` is honored, not
  // swallowed: the lifecycle moves to `failed` (startup aborted by
  // request) and WM_QUIT is posted so run()'s loop exits instead
  // of waiting for a startup that will never be used.
  if (lifecycle_.state() == lifecycle_state::starting) {
    const qcore::result<void> failed =
        lifecycle_.transition(lifecycle_state::failed);
    if (!failed.has_value()) {
      log_host(qcore::logging::level::error,
               "lifecycle transition to failed failed",
               {{"error", failed.error().message}});
      exit_code_ = kExitTeardownFailure;
      return qcore::result<void>::err(failed.error());
    }
    exit_code_ = kExitClean;
    PostQuitMessage(exit_code_);
    return qcore::result<void>::ok();
  }
  if (lifecycle_.state() != lifecycle_state::running &&
      lifecycle_.state() != lifecycle_state::degraded) {
    return qcore::result<void>::ok();
  }
  // D-08: do NOT tear down here. request_shutdown() is called
  // from inside objects the teardown destroys (the window's
  // WM_CLOSE std::function, the bridge's host.shutdown handler,
  // the webview ProcessFailed callback) — destroying a
  // std::function during its own call is undefined behaviour,
  // and the host.shutdown reply was never delivered. Post the
  // teardown to the message loop instead: perform_shutdown()
  // runs after the requesting handler returns, and the bridge
  // reply (posted synchronously when the handler returns) is
  // delivered first. Idempotence is preserved by the lifecycle
  // guard in perform_shutdown().
  if (window_ != nullptr) {
    window_->post_app_message(kShutdownAppMessage);
  }
  return qcore::result<void>::ok();
}

qcore::result<void> host::perform_shutdown() {
  if (lifecycle_.state() != lifecycle_state::running &&
      lifecycle_.state() != lifecycle_state::degraded) {
    return qcore::result<void>::ok();
  }
  const qcore::result<void> shutting_down =
      lifecycle_.transition(lifecycle_state::shutting_down);
  if (!shutting_down.has_value()) {
    log_host(qcore::logging::level::error,
             "lifecycle transition to shutting_down failed",
             {{"error", shutting_down.error().message}});
    exit_code_ = kExitTeardownFailure;
    return qcore::result<void>::err(shutting_down.error());
  }

  reset_first_frame();

  // Bounded teardown (Issue #28): the steps below are synchronous and
  // the WebView2 close can block on a loaded machine. A watchdog
  // thread bounds the whole sequence: on expiry it logs the stuck
  // step, flushes the log, and terminates the process with
  // kExitTeardownFailure. TerminateProcess (not ExitProcess): it runs
  // no DLL detach and takes no loader lock, so it cannot itself hang
  // behind state the stuck UI thread holds. The watchdog thread
  // touches only its own heap state and value copies (step-name
  // literals, the deadline) — never an object this teardown destroys.
  // Each step is timed and logged so a hang is diagnosable from the
  // log alone.
  // REG-197: the record the next start reads is written before the fatal
  // log, so a hung log cannot lose it, and both run under the same bounded
  // helper so neither can delay termination. The path is shared immutable
  // state, not a host member: the watchdog thread must not touch an object this
  // teardown destroys.
  const std::shared_ptr<const std::filesystem::path> teardown_record_path =
      teardown_record_path_;
  auto clean_shutdown_done = std::make_shared<std::atomic<bool>>(false);
  detail::teardown_watchdog watchdog(
      options_.teardown_watchdog_deadline,
      [clean_shutdown_done, teardown_record_path](const char* step) noexcept {
        terminate_after_teardown_failure(
            clean_shutdown_done, teardown_record_path,
            teardown_report{
                .step = step,
                .message =
                    "teardown watchdog fired: teardown did not finish "
                    "within the deadline; terminating the process",
                .context = "during shutdown"});
      });
  if (!watchdog.start() && watchdog.arm_failed()) {
    log_host(qcore::logging::level::warning,
             "teardown watchdog could not start (thread creation "
             "failed); teardown continues unbounded");
  }
  // REG-197 shape, one definition for every site (REG-203): the start is
  // logged as its own record, so a step the watchdog kills is not a censored
  // observation. The completion line is only written when the step returns;
  // without the start line, a stuck step left the log with the watchdog's
  // fatal line and nothing to measure it against, which is why 15 s was never
  // sized from evidence.
  const auto teardown_step = [&watchdog](const char* step, auto&& fn) {
    run_teardown_step(watchdog, step, fn);
  };

  // Step 4: save the window state FIRST, while the HWND is still valid
  // (the window is destroyed further down in this function). Both close
  // paths — WM_CLOSE -> close-requested callback, and the bridge's
  // host.shutdown — funnel through request_shutdown(), so this one call
  // covers both (Step 4, note 2). Best-effort: a failed save never fails
  // shutdown.
  //
  // REG-197: the capture stays on this thread and only the file write is
  // bounded. The capture may ask the window for its monitor, and that query
  // must not move to a helper thread (REG-191 removed exactly that shape);
  // the write is a free function of its arguments that touches no window, no
  // host member and no logger, so it may run anywhere and be abandoned. The
  // outcome is logged here, after the bound has returned or expired, because
  // a detached helper must not call into a logger the teardown may already
  // have flushed.
  teardown_step("save_state", [this] {
    using state_write_outcome = window::state_write_outcome;
    using state_write_result = window::state_write_result;
    if (window_ == nullptr || !options_.window.state_file.has_value()) {
      return;
    }
    // The path was frozen at the end of create(). Without it (the allocation
    // failed there) only this write is skipped; nothing here decides the
    // watchdog.
    const std::shared_ptr<const std::filesystem::path> state_file =
        window_state_path_;
    if (state_file == nullptr) {
      log_host(qcore::logging::level::warning,
               "window state path unavailable; window state not saved");
      return;
    }
    const window::state_to_save state = window_->capture_state_to_save();
    if (!state.valid) {
      return;  // capture logged why; nothing to write
    }
    // The helper writes its outcome through a shared_ptr it holds a reference
    // to, so an abandoned helper writes into an object that outlives it and
    // nothing it captured can dangle.
    auto result = std::make_shared<std::optional<state_write_result>>();
    if (options_.window_state_write_deadline.count() <= 0) {
      *result = write_window_state_file(*state_file, state);
    } else if (!detail::run_bounded(
                   [state_file, state, result] {
                     *result = write_window_state_file(*state_file, state);
                   },
                   options_.window_state_write_deadline)) {
      log_host(qcore::logging::level::warning,
               "window state write did not finish within its deadline; "
               "window state not saved",
               {{"deadline_ms",
                 std::to_string(options_.window_state_write_deadline.count())}});
      return;
    }
    if (!result->has_value()) {
      return;  // the bound reported completion but the write recorded nothing
    }
    const state_write_result outcome = result->value();
    if (outcome.outcome == state_write_outcome::written) {
      log_host(qcore::logging::level::debug,
               "window state saved",
               {{"size", std::to_string(state.width) + "x" +
                             std::to_string(state.height)},
                {"position", std::to_string(state.x) + "," +
                                 std::to_string(state.y)}});
      return;
    }
    if (outcome.outcome == state_write_outcome::nothing_to_write) {
      return;
    }
    const char* reason = "unknown";
    switch (outcome.outcome) {
      case state_write_outcome::directory_missing:
        reason = "directory_missing";
        break;
      case state_write_outcome::directory_not_a_directory:
        reason = "directory_not_a_directory";
        break;
      case state_write_outcome::directory_reparse_point:
        reason = "directory_reparse_point";
        break;
      case state_write_outcome::directory_query_failed:
        reason = "directory_query_failed";
        break;
      case state_write_outcome::temp_open_failed:
        reason = "temp_open_failed";
        break;
      case state_write_outcome::temp_write_failed:
        reason = "temp_write_failed";
        break;
      case state_write_outcome::replace_failed:
        reason = "replace_failed";
        break;
      case state_write_outcome::write_threw:
        reason = "write_threw";
        break;
      case state_write_outcome::written:
      case state_write_outcome::nothing_to_write:
        break;  // handled above
    }
    log_host(qcore::logging::level::warning, "window state not saved",
             {{"reason", std::string(reason)},
              {"code", std::to_string(outcome.code)}});
  });

  // Kill the memory timer first: no sampling callback may fire during
  // teardown. (The timer would die with the window anyway.)
  teardown_step("kill_timer", [this] {
    if (window_ != nullptr) {
      KillTimer(static_cast<HWND>(window_->native_handle()), kMemoryTimerId);
      if (activation_enabled_) {
        KillTimer(static_cast<HWND>(window_->native_handle()),
                  kActivationTimerId);
#ifdef QASSIMZ_TESTING
        {
          const std::lock_guard<std::mutex> lock(host_test_state_mutex());
          host_test_states()[this].activation_timer_killed = true;
        }
#endif
      }
    }
  });

  // Stop the worker (Phase 06 Step 2): ordered shutdown is
  // channel -> worker -> webview -> storage. The supervisor's
  // stop() runs that order internally (worker.shutdown request
  // with a 2 s grace, channel close, worker exit/terminate, job
  // close, pump-thread join) and is bounded well inside the
  // watchdog deadline; the watchdog remains the backstop if it
  // ever wedges. A stop failure is logged but does not change
  // the exit code: the worker is a degradable feature, and the
  // job's kill-on-close still guarantees no orphan survives the
  // process.
  teardown_step("worker_stop", [this] {
    if (worker_ != nullptr) {
      const qcore::result<void> stopped = worker_->stop();
      if (!stopped.has_value()) {
        log_host(qcore::logging::level::warning,
                 "worker stop during teardown failed",
                 {{"error", stopped.error().message}});
      }
    }
  });

  // Close the WebView2 controller. On failure log, record
  // kExitTeardownFailure, but CONTINUE tearing down.
  teardown_step("webview_close", [this] {
    if (webview_ != nullptr) {
      const qcore::result<void> closed = webview_->close();
      if (!closed.has_value()) {
        log_host(qcore::logging::level::error, "webview close failed",
                 {{"error", closed.error().message}});
        exit_code_ = kExitTeardownFailure;
      }
    }
  });

  // Destroy the window (its destructor destroys the HWND) and clear
  // window_handle_ under window_handle_mutex_. From here no window
  // message — and no cross-thread WM_CLOSE post or webview callback —
  // can fire: the controller is closed and the HWND is gone.
  teardown_step("window_reset", [this] { release_window(); });

  const qcore::result<void> stopped =
      lifecycle_.transition(lifecycle_state::stopped);
  if (!stopped.has_value()) {
    log_host(qcore::logging::level::error,
             "lifecycle transition to stopped failed",
             {{"error", stopped.error().message}});
    exit_code_ = kExitTeardownFailure;
  }
  clean_shutdown_done->store(true, std::memory_order_release);
  watchdog.finish();

  // PostQuitMessage exactly once: the running-state guard above plus the
  // shutting_down transition make a second call a no-op, and the posted
  // wParam is the pending exit code (kExitClean, or kExitTeardownFailure
  // on teardown failure).
  PostQuitMessage(exit_code_);
  return qcore::result<void>::ok();
}

// REG-197: reads and removes the record a teardown-watchdog termination left
// behind. Everything here is tolerant by design: a record this code did not
// write, a truncated record, or a record whose fields do not parse yields
// nullopt rather than an error, because the only caller is a startup path
// that must not fail over a diagnostic file.
std::optional<teardown_failure_record> host::take_teardown_failure_record() {
  if (!options_.window.state_file.has_value()) {
    return std::nullopt;
  }
  const std::filesystem::path record_path =
      teardown_failure_record_path(options_);
  std::ifstream in(record_path, std::ios::binary);
  if (!in) {
    return std::nullopt;  // clean last exit, or no record was written
  }
  std::string text(kTeardownFailureRecordMaxBytes, '\0');
  in.read(text.data(), static_cast<std::streamsize>(text.size()));
  text.resize(static_cast<std::size_t>(in.gcount()));
  in.close();
  // Consumed on read: one termination is reported once, even if the app
  // crashes before it finishes showing the notice.
  std::error_code remove_error;
  std::filesystem::remove(record_path, remove_error);

  teardown_failure_record record;
  bool saw_reason = false;
  std::size_t pos = 0;
  while (pos < text.size()) {
    const std::size_t line_end = text.find('\n', pos);
    const std::string_view line(
        text.data() + pos,
        (line_end == std::string::npos ? text.size() : line_end) - pos);
    pos = line_end == std::string::npos ? text.size() : line_end + 1;
    const std::size_t equals = line.find('=');
    if (equals == std::string_view::npos) {
      continue;
    }
    const std::string_view key = line.substr(0, equals);
    const std::string_view value = line.substr(equals + 1);
    if (key == "reason") {
      record.reason.assign(value);
      saw_reason = true;
    } else if (key == "step") {
      record.step.assign(value);
    } else if (key == "exit_code") {
      int code = 0;
      bool any_digit = false;
      for (const char c : value) {
        if (c < '0' || c > '9') {
          break;
        }
        code = code * 10 + (c - '0');
        any_digit = true;
      }
      if (any_digit) {
        record.exit_code = code;
      }
    }
  }
  if (!saw_reason) {
    return std::nullopt;
  }
  return record;
}

void host::release_window() {
  std::lock_guard<std::mutex> lock(window_handle_mutex_);
  window_handle_ = nullptr;
  // F-02: window_.reset() runs DestroyWindow under this lock;
  // WM_DESTROY/WM_NCDESTROY must not call back into the host (see
  // window.cpp). The flag lets request_shutdown() trip in debug
  // builds if that constraint is ever broken.
  window_destroy_under_mutex_.store(true, std::memory_order_release);
  window_.reset();
  window_destroy_under_mutex_.store(false, std::memory_order_release);
}

// App-layer extensibility (Wave 2, item 4 — see host.hpp): thin forwards
// onto the bridge / webview. No new semantics here: duplicate rejection
// is the bridge's, the event shape is make_event's, and a post failure
// is the adapter's. UI-thread-only, like every other host method.
void host::handle_web_message(const std::string& raw) {
  const std::size_t size = raw.size();
  // The adapter already origin-checked (the WebMessageReceived source
  // must be the mapped host), so the single-arg overload is the right
  // one. A response is posted back; a dropped message (err) is logged
  // and gets no response.
  const qcore::result<std::string> response = bridge_.handle_incoming(raw);
  if (!response.has_value()) {
    // Dropped (bad_origin / message_too_large): the bridge already
    // logged the rejection (code+id+size). This log carries size and
    // the protocol code only — never any payload content (the type is
    // not re-parsed here just for logging).
    log_host(qcore::logging::level::warning,
             "incoming bridge message dropped",
             {{"size", std::to_string(size)},
              {"error", response.error().message}});
    return;
  }
#ifdef QASSIMZ_TESTING
  {
    const std::lock_guard<std::mutex> lock(host_test_state_mutex());
    host_test_state& state = host_test_states()[this];
    state.last_bridge_reply = response.value();
    const std::string reply_id = test_envelope_id(response.value());
    if (!reply_id.empty()) {
      state.bridge_replies_by_id[reply_id] = response.value();
    }
  }
#endif
  if (webview_ == nullptr) {
    return;
  }
  const qcore::result<void> posted = webview_->post_message(response.value());
  if (!posted.has_value()) {
    log_host(qcore::logging::level::warning,
             "failed to post bridge response",
             {{"size", std::to_string(size)},
              {"error", posted.error().message}});
  }
}

#ifdef QASSIMZ_TESTING
void host::simulate_web_message_for_test(std::string raw) {
  {
    const std::lock_guard<std::mutex> lock(host_test_state_mutex());
    host_test_states()[this].pending_test_message = std::move(raw);
  }
  if (window_ != nullptr) {
    window_->post_app_message(kTestMessageAppMessage);
  }
}

std::string host::bridge_reply_for_id_for_test(const std::string& id) const {
  const std::lock_guard<std::mutex> lock(host_test_state_mutex());
  const auto it = host_test_states().find(this);
  if (it == host_test_states().end()) {
    return {};
  }
  const auto reply = it->second.bridge_replies_by_id.find(id);
  if (reply == it->second.bridge_replies_by_id.end()) {
    return {};
  }
  return reply->second;
}

std::string host::last_bridge_reply_for_test() const {
  const std::lock_guard<std::mutex> lock(host_test_state_mutex());
  const auto it = host_test_states().find(this);
  if (it == host_test_states().end()) {
    return {};
  }
  return it->second.last_bridge_reply;
}

void host::run_on_ui_for_test(std::function<void()> action) {
  {
    const std::lock_guard<std::mutex> lock(host_test_state_mutex());
    host_test_states()[this].pending_test_action = std::move(action);
  }
  if (window_ != nullptr) {
    window_->post_app_message(kTestActionAppMessage);
  }
}

void* host::cached_window_handle_for_test() const {
  std::lock_guard<std::mutex> lock(window_handle_mutex_);
  return window_handle_;
}

void host::poll_worker_status_for_test() { poll_worker_status(); }

int host::worker_setup_error_code_for_test() const {
  const std::lock_guard<std::mutex> lock(host_test_state_mutex());
  const auto it = host_test_states().find(this);
  if (it == host_test_states().end()) {
    return 0;
  }
  return it->second.worker_setup_error_code;
}

std::string host::last_document_open_event_for_test() const {
  const std::lock_guard<std::mutex> lock(host_test_state_mutex());
  const auto it = host_test_states().find(this);
  if (it == host_test_states().end()) {
    return {};
  }
  return it->second.last_document_open_event;
}

std::uint64_t host::activation_timer_ticks_for_test() const {
  const std::lock_guard<std::mutex> lock(host_test_state_mutex());
  const auto it = host_test_states().find(this);
  if (it == host_test_states().end()) {
    return 0;
  }
  return it->second.activation_timer_ticks;
}

bool host::activation_timer_killed_for_test() const {
  const std::lock_guard<std::mutex> lock(host_test_state_mutex());
  const auto it = host_test_states().find(this);
  if (it == host_test_states().end()) {
    return false;
  }
  return it->second.activation_timer_killed;
}

void host::poll_activation_for_test() { poll_activation(); }
#endif

pending_document host::pending_document_state() const {
  return pending_activation_.get();
}

bool host::ack_pending_document() noexcept {
  return pending_activation_.ack();
}

void host::set_pending_document(const activation_request& request) {
  pending_activation_.set(request);
}

qcore::result<void> host::register_handler(std::string type,
                                           bridge::handler fn) {
  return bridge_.register_handler(std::move(type), std::move(fn));
}

qcore::result<void> host::register_handler(
    std::string type, bridge::handler fn,
    bridge::payload_validator validator) {
  return bridge_.register_handler(std::move(type), std::move(fn),
                                  std::move(validator));
}

qcore::result<void> host::emit_event(const std::string& type,
                                     const json_value& payload) {
  if (!payload.is_object()) {
    return qcore::result<void>::err(host_error(
        qcore::errors::kInvalidArgument,
        "emit_event: payload must be an object for event '" + type + "'"));
  }
  if (webview_ == nullptr) {
    return qcore::result<void>::err(host_error(
        qcore::errors::kInternal,
        "emit_event: webview is not ready for event '" + type + "'"));
  }
  return webview_->post_message(bridge_.make_event(type, payload));
}

host_storage_status host::storage_status() const {
  host_storage_status status;
  if (storage_ == nullptr) {
    return status;  // storage disabled (empty storage_root)
  }
  const storage_state current = storage_->state();
  status.enabled = true;
  status.degraded = current.degraded;
  status.notes = current.degraded_notes;
  return status;
}

qcore::storage::database* host::database() noexcept {
  // The runtime owns the one connection to qassimz.db, and a database is
  // confined to the thread that opened it (the UI thread, which is also
  // the thread bridge handlers dispatch on). Lending the connection is
  // what keeps a second writer out of state the instance lock and the
  // migration path already govern.
  return storage_ != nullptr ? &storage_->database() : nullptr;
}

void host::emit_storage_status() {
  if (webview_ == nullptr) {
    return;
  }
  const host_storage_status status = storage_status();
  std::string notes;
  for (const std::string& note : status.notes) {
    if (!notes.empty()) {
      notes += '\n';
    }
    notes += note;
  }
  const std::string event = bridge_.make_event(
      "host.storage_status",
      json_value::object({{"enabled", json_value::boolean(status.enabled)},
                          {"degraded", json_value::boolean(status.degraded)},
                          {"notes", json_value::string(notes)}}));
  const qcore::result<void> posted = webview_->post_message(event);
  if (!posted.has_value()) {
    log_host(qcore::logging::level::warning,
             "failed to post storage_status event",
             {{"error", posted.error().message}});
  }
}

host_worker_status host::worker_status() const {
  host_worker_status status;
  status.enabled = options_.enable_worker;
  if (!status.enabled) {
    // D-27: intentionally keep "disabled" (rather than "stopped")
    // when enable_worker is false so callers can distinguish a
    // worker that was never requested ("disabled", enabled=false)
    // from a requested worker whose supervisor stopped cleanly
    // ("stopped", enabled=true).
    return status;
  }
  if (worker_ == nullptr) {
    // Requested but absent: creation or start() failed. The
    // reason rides along so the app can show it instead of the
    // failure living only in a log line.
    status.state = "failed";
    status.degraded = true;
    status.failure_reason = worker_setup_failure_;
    status.last_error = worker_setup_failure_;
    return status;
  }
  // Qualified: the member function name worker_status hides the
  // qcore::host::worker_status type inside this scope.
  const ::qcore::host::worker_status current = worker_->status();
  status.state = std::string(worker_state_name(current.state));
  status.restart_count = current.restart_count;
  status.worker_pid = current.worker_pid;
  status.degraded = current.degraded();
  status.dropped_log_lines = current.dropped_log_lines;
  if (current.last_error.has_value()) {
    status.last_error =
        std::to_string(current.last_error.value().code) + ": " +
        current.last_error.value().message;
  }
  if (current.state == worker_state::failed) {
    status.failure_reason = status.last_error;
  }
  return status;
}

qcore::result<std::vector<std::uint8_t>> host::call_worker_sync(
    std::string type, std::vector<std::uint8_t> payload,
    std::chrono::milliseconds timeout) {
  if (g_in_worker_callback) {
    return qcore::result<std::vector<std::uint8_t>>::err(host_error(
        qcore::errors::kInvalidArgument,
        "call_worker_sync cannot be called from inside a worker callback"));
  }
  if (!options_.enable_worker || worker_ == nullptr) {
    return qcore::result<std::vector<std::uint8_t>>::err(
        host_error(qcore::ipc::errors::kIpcNotConnected,
                   "worker is not enabled"));
  }
  const ::qcore::host::worker_status current = worker_->status();
  if (current.state == worker_state::stopped ||
      current.state == worker_state::stopping) {
    return qcore::result<std::vector<std::uint8_t>>::err(
        host_error(qcore::ipc::errors::kIpcNotConnected,
                   "worker supervisor is stopped"));
  }

  struct sync_call_state {
    std::mutex mutex;
    std::condition_variable cv;
    qcore::result<std::vector<std::uint8_t>> outcome =
        qcore::result<std::vector<std::uint8_t>>::err(
            host_error(qcore::ipc::errors::kIpcTimeout,
                       "worker call timed out"));
    bool done = false;
  };
  auto state = std::make_shared<sync_call_state>();
  worker_->call(
      std::move(type), std::move(payload),
      [state](qcore::result<std::vector<std::uint8_t>> reply) {
        const worker_callback_scope_guard guard;
        {
          std::lock_guard<std::mutex> lock(state->mutex);
          state->outcome = std::move(reply);
          state->done = true;
        }
        state->cv.notify_one();
      });

  const std::chrono::milliseconds bounded =
      timeout < std::chrono::milliseconds::zero()
          ? std::chrono::milliseconds::zero()
          : timeout;
  std::unique_lock<std::mutex> lock(state->mutex);
  if (!state->cv.wait_for(lock, bounded,
                          [&state] { return state->done; })) {
    return qcore::result<std::vector<std::uint8_t>>::err(
        host_error(qcore::ipc::errors::kIpcTimeout,
                   "worker call timed out"));
  }
  return std::move(state->outcome);
}

qcore::result<void> host::queue_first_frame_picker(
    std::function<qcore::result<bool>()> picker) {
  if (!first_frame_ || !window_ || !picker || first_frame_->picker ||
      first_frame_->picker_open || first_frame_->active ||
      lifecycle_.state() != lifecycle_state::running ||
      shutdown_requested_.load(std::memory_order_acquire)) {
    return qcore::result<void>::err(host_error(qcore::errors::kInvalidArgument,
                                               "preview picker is unavailable"));
  }
  first_frame_->picker = std::move(picker);
  if (::PostMessageW(static_cast<HWND>(window_handle()), WM_APP + kFirstFramePickerAppMessage,
                      0, 0) == FALSE) {
    first_frame_->picker = {};
    return qcore::result<void>::err(host_error(qcore::errors::kIoError,
                                               "could not queue the preview picker"));
  }
  return qcore::result<void>::ok();
}

void host::show_first_frame_picker() {
  if (!first_frame_ || !first_frame_->picker ||
      shutdown_requested_.load(std::memory_order_acquire)) {
    return;
  }
  auto picker = std::move(first_frame_->picker);
  first_frame_->picker = {};
  first_frame_->picker_open = true;
  const auto epoch = first_frame_->page_epoch;
  first_frame_->picker_epoch = epoch;
  const auto native = static_cast<HWND>(window_handle());
  const qcore::scope_exit close_picker([this, native]() noexcept {
    first_frame_->picker_open = false;
    if (first_frame_->shutdown_deferred) {
      first_frame_->shutdown_deferred = false;
      ::PostMessageW(native, WM_APP + kShutdownAppMessage, 0, 0);
    }
  });
  try {
    const auto selected = picker();
    if (epoch != first_frame_->page_epoch || shutdown_requested_.load(std::memory_order_acquire)) {
      return;
    }
    if (!selected.has_value() || !selected.value()) {
      const auto type = selected.has_value() ? "host.first_frame_cancelled" : "host.first_frame_failed";
      (void)emit_event(type, json_value::object({}));
    }
  } catch (...) {
    detail::log_best_effort_noexcept([] {
      log_host(qcore::logging::level::warning, "first-frame picker failed");
    });
  }
}

qcore::result<void> host::request_first_frame(const std::filesystem::path& selected) {
  if (!first_frame_ || !worker_ || lifecycle_.state() != lifecycle_state::running ||
      shutdown_requested_.load(std::memory_order_acquire) ||
      (first_frame_->picker_open && first_frame_->picker_epoch != first_frame_->page_epoch)) {
    return qcore::result<void>::err(host_error(qcore::errors::kInvalidArgument,
                                               "first-frame preview is unavailable"));
  }
  if (first_frame_->active) {
    return qcore::result<void>::err(host_error(qcore::ipc::errors::kIpcTooManyPending,
                                               "a frame preview is already pending"));
  }
  const auto root = selected.root_name().native();
  if (!selected.is_absolute() || root.size() != 2U || root[1] != L':' ||
      ::GetDriveTypeW(selected.root_path().c_str()) != DRIVE_FIXED) {
    return qcore::result<void>::err(host_error(qcore::errors::kInvalidArgument,
                                               "select a local file on a fixed drive"));
  }
  auto selected_file = qcore::security::open_file_no_reparse(selected);
  if (!selected_file.has_value()) {
    return qcore::result<void>::err(selected_file.error());
  }
  auto input = std::make_shared<qcore::security::unique_file_handle>(
      std::move(selected_file).take_value());
  LARGE_INTEGER size{};
  if (::GetFileType(input->native_handle()) != FILE_TYPE_DISK ||
      ::GetFileSizeEx(input->native_handle(), &size) == FALSE || size.QuadPart <= 0 ||
      static_cast<std::uint64_t>(size.QuadPart) > qcore::ipc::kFirstFrameMaxInput) {
    return qcore::result<void>::err(host_error(qcore::errors::kInvalidArgument,
                                               "selected file is empty, inaccessible or too large"));
  }
  auto output = std::make_shared<qcore::security::unique_file_handle>(
      ::CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                           qcore::ipc::kFirstFrameOutputCapacity, nullptr));
  if (!*output) {
    return qcore::result<void>::err(host_error(qcore::errors::kIoError,
                                               "could not allocate preview output"));
  }
  auto work = std::make_shared<detail::first_frame_work>();
  work->output = output;
  work->window = static_cast<HWND>(window_handle());
  first_frame_->store.clear();
  first_frame_->active = work;
  worker_->call_first_frame({std::move(input), std::move(output)},
      [work](qcore::result<std::vector<std::uint8_t>> reply) {
        const std::lock_guard<std::mutex> lock(work->mutex);
        work->reply.emplace(std::move(reply));
        if (work->window) {
          ::PostMessageW(work->window, WM_APP + kFirstFrameAppMessage, 0, 0);
        }
      });
  return qcore::result<void>::ok();
}

void host::reset_first_frame() {
  if (!first_frame_) {
    return;
  }
  first_frame_->store.clear();
  ++first_frame_->page_epoch;
  first_frame_->picker = {};
  if (const auto work = first_frame_->active) {
    const std::lock_guard<std::mutex> lock(work->mutex);
    work->cancelled = true;
    work->window = nullptr;
    if (work->reply) {
      first_frame_->active.reset();
    }
  }
}

void host::deliver_first_frame() {
  if (!first_frame_ || !first_frame_->active ||
      shutdown_requested_.load(std::memory_order_acquire)) {
    return;
  }
  const auto work = first_frame_->active;
  std::optional<qcore::result<std::vector<std::uint8_t>>> reply;
  {
    const std::lock_guard<std::mutex> lock(work->mutex);
    if (!work->reply) {
      return;
    }
    if (work->cancelled) {
      first_frame_->active.reset();
      return;
    }
    reply = std::move(work->reply);
    work->window = nullptr;
  }
  first_frame_->active.reset();
  const auto failed = [this] {
    (void)emit_event("host.first_frame_failed", json_value::object({}));
  };
  if (!reply->has_value()) {
    failed();
    return;
  }
  const auto decoded = qcore::ipc::parse_first_frame_reply(reply->value());
  if (!decoded) {
    failed();
    return;
  }
  const auto* bytes = static_cast<const std::uint8_t*>(::MapViewOfFile(
      work->output->native_handle(), FILE_MAP_READ, 0, 0, decoded->png_size));
  if (bytes == nullptr) {
    failed();
    return;
  }
  const qcore::scope_exit unmap([bytes]() noexcept { ::UnmapViewOfFile(bytes); });
  const auto png = std::make_shared<const std::vector<std::uint8_t>>(
      bytes, bytes + decoded->png_size);
  qcore::ipc::cng_token_source random;
  auto token = random.next_token();
  if (!token.has_value()) {
    failed();
    return;
  }
  constexpr std::string_view hex = "0123456789abcdef";
  std::string id;
  id.reserve(32);
  auto random_bytes = std::move(token).take_value();
  for (const auto byte : std::span(random_bytes).first<16>()) {
    id.push_back(hex[byte >> 4U]);
    id.push_back(hex[byte & 0x0fU]);
  }
  qcore::ipc::wipe_session_token(random_bytes);
  if (!first_frame_->store.publish({id, decoded->width, decoded->height, png},
          detail::first_frame_result_store::clock::now() + std::chrono::seconds{30})) {
    failed();
    return;
  }
  log_host(qcore::logging::level::info, "first frame published",
           {{"transfer_id", id},
            {"bytes", std::to_string(decoded->png_size)},
            {"width", std::to_string(decoded->width)},
            {"height", std::to_string(decoded->height)}});
  const std::string url = "https://" + options_.webview.security.allowed_host + "/results/" + id;
  const auto delivered = emit_event("host.result_ready", json_value::object({
      {"transfer_id", json_value::string(id)}, {"url", json_value::string(url)},
      {"mime", json_value::string("image/png")},
      {"byte_size", json_value::unsigned_integer(decoded->png_size)},
      {"width", json_value::unsigned_integer(decoded->width)},
      {"height", json_value::unsigned_integer(decoded->height)},
      {"frame_number", json_value::integer(0)}}));
  if (!delivered.has_value()) {
    first_frame_->store.clear();
  }
}

void* host::window_handle() const noexcept {
  return window_ != nullptr ? window_->native_handle() : nullptr;
}

void host::emit_worker_status() {
  if (webview_ == nullptr) {
    return;  // on_ready emits once the webview exists
  }
  const host_worker_status status = worker_status();
  const std::string event = bridge_.make_event(
      "host.worker_status",
      json_value::object(
          {{"enabled", json_value::boolean(status.enabled)},
           {"state", json_value::string(status.state)},
           {"restart_count",
            json_value::unsigned_integer(status.restart_count)},
           {"degraded", json_value::boolean(status.degraded)},
           {"failure_reason", json_value::string(status.failure_reason)},
           {"dropped_log_lines",
            json_value::unsigned_integer(status.dropped_log_lines)},
           {"last_error", json_value::string(status.last_error)}}));
  const qcore::result<void> posted = webview_->post_message(event);
  if (!posted.has_value()) {
    // Baseline deliberately NOT updated: the next timer poll
    // retries the emission instead of swallowing the change
    // (e.g. a poll that fired before the webview was created).
    log_host(qcore::logging::level::warning,
             "failed to post worker_status event",
             {{"error", posted.error().message}});
    return;
  }
  last_worker_event_key_ = status.state + "|" +
                           std::to_string(status.restart_count) + "|" +
                           status.last_error;
}

void host::note_degradation(std::string reason, bool worker_episode,
                            const host_worker_status* worker_snapshot) {
  // D-28: snapshot worker and storage status at queue time so
  // deliver_degradations() reports the state that actually triggered
  // the episode rather than live state after a later recovery.
  queued_degradation entry;
  entry.reason = std::move(reason);
  if (worker_snapshot != nullptr) {
    entry.worker = *worker_snapshot;
  } else {
    entry.worker = worker_status();
  }
  entry.storage = storage_status();
  entry.worker_episode = worker_episode;
  pending_degradations_.push_back(std::move(entry));
  if (window_ != nullptr) {
    window_->post_app_message(kDegradationAppMessage);
  }
}

void host::deliver_degradations() {
  // D-09: re-entry guard. on_degraded may show a modal box whose
  // nested loop dispatches the next degradation message while
  // this delivery is still on the stack; the re-entrant call
  // must not raise a second box — the reasons stay pending and
  // the outer delivery re-posts when it finishes.
  if (delivering_degradations_) {
    return;
  }
  // D-09: a shutdown requested during a box latches
  // shutdown_requested_ but deliberately does not move the
  // lifecycle state until the posted teardown runs — so the
  // latch, not the state, is what stops a second box here.
  if (shutdown_requested_.load(std::memory_order_acquire)) {
    pending_degradations_.clear();
    return;
  }
  if (pending_degradations_.empty()) {
    return;
  }
  delivering_degradations_ = true;
  std::vector<queued_degradation> queued;
  queued.swap(pending_degradations_);
  std::vector<host_worker_status> worker_episodes;
  for (const queued_degradation& entry : queued) {
    std::string storage_notes;
    for (const std::string& note : entry.storage.notes) {
      if (!storage_notes.empty()) {
        storage_notes += '\n';
      }
      storage_notes += note;
    }
    log_host(qcore::logging::level::warning, "degradation surfaced",
             {{"reason", entry.reason}});
    if (webview_ != nullptr) {
      const std::string event = bridge_.make_event(
          "host.degradation",
          json_value::object(
              {{"reason", json_value::string(entry.reason)},
               {"worker_state", json_value::string(entry.worker.state)},
               {"worker_failure_reason",
                json_value::string(entry.worker.failure_reason)},
               {"storage_degraded",
                json_value::boolean(entry.storage.degraded)},
               {"storage_notes", json_value::string(storage_notes)}}));
      const qcore::result<void> posted = webview_->post_message(event);
      if (!posted.has_value()) {
        log_host(qcore::logging::level::warning,
                 "failed to post degradation event",
                 {{"error", posted.error().message}});
      }
    }
    if (entry.worker_episode) {
      worker_episodes.push_back(entry.worker);
    }
    if (options_.on_degraded) {
      const bool shutdown_before =
          shutdown_requested_.load(std::memory_order_acquire);
      {
        // N-01: while this guard is alive, the shutdown path
        // records requests instead of running the teardown
        // under the callback (and any modal box it shows).
        delivery_active_guard delivery_guard(degradation_delivery_active_);
        try {
          options_.on_degraded(entry.reason);
        } catch (...) {
          log_host(qcore::logging::level::warning,
                   "on_degraded callback threw", {{"reason", entry.reason}});
        }
      }
      // The guard has cleared the flag and the callback frame is
      // gone: a shutdown recorded during the callback now runs
      // its teardown from the message loop.
      if (!shutdown_before &&
          shutdown_requested_.load(std::memory_order_acquire) &&
          window_ != nullptr) {
        window_->post_app_message(kShutdownAppMessage);
      }
    }
    // D-09: on_degraded may show a modal box whose nested loop
    // pumps messages — a shutdown requested during the box is
    // latched (N-01 defers its teardown until the callback
    // returns, and the teardown post above is already queued),
    // so stop delivering: no second box, no event post into a
    // closing webview.
    if (lifecycle_.state() != lifecycle_state::running ||
        shutdown_requested_.load(std::memory_order_acquire)) {
      log_host(qcore::logging::level::warning,
               "degradation delivery stopped: host is shutting down",
               {{"undelivered", std::to_string(queued.size())}});
      delivering_degradations_ = false;
      return;
    }
  }
  if (options_.on_worker_failed) {
    for (const host_worker_status& failed_worker : worker_episodes) {
      const bool shutdown_before =
          shutdown_requested_.load(std::memory_order_acquire);
      {
        delivery_active_guard delivery_guard(degradation_delivery_active_);
        try {
          options_.on_worker_failed(failed_worker);
        } catch (...) {
          log_host(qcore::logging::level::warning,
                   "on_worker_failed callback threw",
                   {{"error", failed_worker.last_error}});
        }
      }
      if (!shutdown_before &&
          shutdown_requested_.load(std::memory_order_acquire) &&
          window_ != nullptr) {
        window_->post_app_message(kShutdownAppMessage);
      }
      if (lifecycle_.state() != lifecycle_state::running ||
          shutdown_requested_.load(std::memory_order_acquire)) {
        delivering_degradations_ = false;
        return;
      }
    }
  }
  delivering_degradations_ = false;
  // Reasons noted while a box was up (re-entry guard above) are
  // delivered by a fresh posted round, one box at a time.
  if (!pending_degradations_.empty() && window_ != nullptr &&
      lifecycle_.state() == lifecycle_state::running &&
      !shutdown_requested_.load(std::memory_order_acquire)) {
    window_->post_app_message(kDegradationAppMessage);
  }
}

void host::poll_storage_status() {
  if (storage_ == nullptr ||
      lifecycle_.state() != lifecycle_state::running) {
    return;
  }
  // D-05: the periodic probe is the producer — a real storage
  // operation whose failure is recorded through the runtime-
  // error path. Without it this poll only ever read errors
  // recorded during startup.
  static_cast<void>(storage_->probe());
  const storage_state state = storage_->state();
  if (!state.last_runtime_error.has_value()) {
    return;  // the runtime already re-armed the episode
  }
  if (state.runtime_error_episode == 0 ||
      state.runtime_error_episode == last_storage_degradation_episode_) {
    return;  // same episode, already surfaced
  }
  last_storage_degradation_episode_ = state.runtime_error_episode;
  note_degradation("storage error after startup: " +
                       std::to_string(state.last_runtime_error->code) + ": " +
                       state.last_runtime_error->message,
                   false);
}

void host::poll_worker_status() {
  if (worker_ == nullptr) {
    return;
  }
  const host_worker_status status = worker_status();
  // Worker failure after startup must be visible (Step 1 rule):
  // queue the episode for message-loop delivery exactly once,
  // at the first poll where the worker is `failed` and the host
  // is `running`. The latch is set when the episode is queued:
  // a failure that lands before the host reaches `running` (but
  // after create()'s first-outcome wait, which is what the
  // app's startup surface reports) must still surface once the
  // host is up — latching it silently here would leave the
  // user with no signal at all. Recovery to `running` re-arms
  // the latch. Delivery (bridge event + callbacks + any UI)
  // happens in deliver_degradations(), never in this timer
  // path. This check runs before the event-key early return
  // below so a lifecycle transition alone can queue it.
  if (status.state == "running") {
    worker_failure_notified_ = false;
  } else if (status.state == "failed" && !worker_failure_notified_ &&
             lifecycle_.state() == lifecycle_state::running) {
    worker_failure_notified_ = true;
    note_degradation("worker failed: " + status.failure_reason, true, &status);
  }
  const std::string key = status.state + "|" +
                          std::to_string(status.restart_count) + "|" +
                          status.last_error;
  if (key == last_worker_event_key_) {
    return;
  }
  log_host(qcore::logging::level::info, "worker state changed",
           {{"state", status.state},
            {"restarts", std::to_string(status.restart_count)},
            {"error", status.last_error}});
  emit_worker_status();
}

void host::poll_activation() {
  if (!activation_enabled_ ||
      lifecycle_.state() != lifecycle_state::running ||
      shutdown_requested_.load(std::memory_order_acquire)) {
    return;
  }
#ifdef QASSIMZ_TESTING
  {
    const std::lock_guard<std::mutex> lock(host_test_state_mutex());
    host_test_states()[this].activation_timer_ticks += 1;
  }
#endif
  const std::optional<activation_request> accepted =
      poll_activation_once(options_.activation_root, activation_dedupe_);
  if (!accepted.has_value()) {
    return;
  }
  const activation_request& request = *accepted;
  pending_activation_.set(request);
  const std::string event = bridge_.make_event(
      "host.document_open", document_open_payload(pending_activation_.get()));
#ifdef QASSIMZ_TESTING
  {
    const std::lock_guard<std::mutex> lock(host_test_state_mutex());
    host_test_states()[this].last_document_open_event = event;
  }
#endif
  if (webview_ != nullptr) {
    const qcore::result<void> posted = webview_->post_message(event);
    if (!posted.has_value()) {
      log_host(qcore::logging::level::warning,
               "failed to post host.document_open event",
               {{"error", posted.error().message}});
    }
  }
  if (options_.on_activation) {
    try {
      options_.on_activation(request);
    } catch (...) {
      log_host(qcore::logging::level::warning,
               "on_activation callback threw");
    }
  }
}

}  // namespace qcore::host
