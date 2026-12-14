// qcore::host::worker_supervisor — owns the IPC worker process and
// its channel for the host (Phase 06 Step 2).
//
// The supervisor launches qassimz-ipc-worker inside a Job Object
// (kill-on-close, no breakaway), connects over a per-supervisor
// Named Pipe, performs the versioned handshake, proves liveness
// with a worker.ping round-trip, and restarts the worker with
// bounded backoff when it dies. A worker crash never takes the
// host down: the supervisor degrades to a visible failed state
// after the restart budget is spent.
//
// Threading (docs/IPC_THREADING_CONTRACT.md): ONE dedicated pump
// thread owns the channel, transport, router, job object, and
// child process for their whole lives — every call into them and
// their destruction happens on that thread. The public API is
// mailbox-only from other threads:
//
//   * start() / stop() / status() / wait_first_outcome() are safe
//     to call from any thread (stop() blocks until the pump thread
//     has joined; both start() and stop() reject calls from a
//     call() callback on the pump thread with kInvalidArgument).
//   * call() queues the request; the callback runs ON THE PUMP
//     THREAD when the worker answers or the request fails. Callers
//     that need another thread (UI, disk) must hand work across
//     explicitly. When no pump thread exists (never started,
//     stopped, or terminally failed) the callback instead runs on
//     the calling thread with kIpcNotConnected — there is no pump
//     thread to run it on, and the request must still complete
//     exactly once.
//   * The destructor calls stop(), or routes destruction through a
//     deferred cleanup thread when invoked from a call() callback
//     on the pump thread (D-23).
//
// Identity checks on every connection (both directions, fail
// closed): the pipe DACL admits the current user SID only; the
// transport verifies the connecting client's PID equals the
// launched worker's PID (plus readable-token + SID inspection);
// the worker verifies the pipe server's PID equals the host PID
// it was given; the handshake then proves possession of the
// per-launch 32-byte session token (delivered via the worker's
// environment, never the command line). The worker peer is
// authorized for nothing: empty request and event allowlists.
//
// Before any of that, each launch verifies the worker binary
// itself (Phase 06 Step 3, require_signed_worker): Authenticode
// signature with a pinned signer thumbprint, then the signed
// worker manifest (Ed25519 through the pinned production keys,
// SHA-256 of the exe bytes, persistent rollback guard). A
// verification failure is terminal: the worker never spawns.
#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/result.hpp"

// qcore-security types cross this header only as pointers, a
// std::function parameter, and a 32-byte digest value, so they
// are forward-declared here instead of included: consumers of
// qcore-host do not need the qcore-security headers (the link
// stays PRIVATE in CMake). The .cpp includes the real headers.
namespace qcore::security {
class rollback_guard;
class revocation_timestamp_store;
struct signed_payload_request;
class unique_file_handle;
}  // namespace qcore::security

namespace qcore::logging {
class logger;
}  // namespace qcore::logging

namespace qcore::host {

enum class worker_state : std::uint8_t {
  stopped,     // not started, or stop() completed
  starting,    // launching / connecting / handshaking
  running,     // connected and ping-proven
  restarting,  // failed, waiting out the restart backoff
  failed,      // restart budget spent (terminal until start() again)
  stopping,    // ordered shutdown in progress
};

// Stable lowercase name for logs and the bridge event.
std::string_view worker_state_name(worker_state state) noexcept;

struct worker_supervisor_options {
  // Worker executable. Empty = qassimz-ipc-worker.exe beside the
  // current process executable (the shipped layout).
  std::filesystem::path worker_exe;
  // Budget for one launch's connect + handshake. Also the
  // channel's handshake deadline.
  std::chrono::milliseconds handshake_timeout{5000};
  // Bounded restart (supervision_policy): restarts allowed after
  // consecutive failures before the terminal failed state.
  std::uint32_t max_restarts{5};
  std::chrono::milliseconds restart_base_delay{250};
  std::chrono::milliseconds restart_max_delay{5000};
  // A connection surviving this long resets the failure count.
  std::chrono::milliseconds stability_period{10000};
  // Extra worker environment variables, merged over the token /
  // host-pid pair the supervisor always sets. Production passes
  // none; tests use it for the worker's QASSIMZ_TESTING modes.
  std::vector<std::pair<std::string, std::string>> extra_env;
  // REG-264 (v1 containment): run the worker inside an AppContainer whose SID
  // is derived from a fixed profile name at every start. When the profile
  // cannot be created or resolved the launch FAILS - there is no fallback to an
  // unrestricted worker, because a silent fallback would ship the unsandboxed
  // path exactly when the sandbox broke. Tests that spawn the unsigned test
  // worker may opt out explicitly, and the opt-out is logged once per cycle.
  bool require_app_container = true;
  // Pre-launch binary verification (Phase 06 Step 3). When true
  // (the secure default), every launch first verifies the worker
  // executable: Authenticode signature + pinned signer thumbprint
  // (verify_authenticode_file), then the signed worker manifest
  // (worker-manifest.json + worker-manifest.sig beside the exe:
  // Ed25519 signature through the pinned production keys, SHA-256
  // of the exe bytes, rollback guard). A verification failure is
  // terminal — the worker is never spawned, no restart budget is
  // consumed, and the state is failed with the real security
  // error. Tests that spawn the unsigned test worker set this
  // false explicitly (the skip is logged, never silent); the
  // shipped app never does.
  bool require_signed_worker = true;
  // SHA-256 thumbprint of the expected Authenticode signer leaf
  // certificate (the same 32-byte digest qcore-security calls
  // sha256_digest). Required when require_signed_worker is true
  // and no authenticode_verifier is injected: unset fails every
  // launch closed with kSecurityNotConfigured (the honest
  // posture until a code-signing certificate exists).
  std::optional<std::array<std::uint8_t, 32>> worker_signer_thumbprint;
  // Order 52: SHA-256 content pin for the worker executable. When
  // set (or when the build generated a pin — the production
  // default from qassimz_worker_digest.h), a worker whose bytes
  // hash to this digest is trusted without an Authenticode
  // certificate; the Authenticode path remains as the alternative
  // for a future certificate. A digest mismatch with no approved
  // signature fails the launch with
  // kSecurityWorkerIntegrityMismatch. Tests inject the pin here;
  // production leaves it empty and uses the build pin.
  std::optional<std::array<std::uint8_t, 32>> worker_digest_pin;
  // Non-owning rollback guard for manifest verification (the
  // host passes the storage runtime's persistent guard, so
  // rollback state survives restarts). Required when
  // require_signed_worker is true and no manifest_verifier is
  // injected; create() rejects the combination otherwise. Must
  // outlive the supervisor.
  qcore::security::rollback_guard* rollback_guard = nullptr;
  // Non-owning revocation-check timestamp store handed to
  // Authenticode verification (the D2 offline policy reads it).
  // May be null: offline revocation then fails closed.
  qcore::security::revocation_timestamp_store* revocation_store = nullptr;
  // Manifest signature/rollback verifier seam. Empty = the
  // production default: verify_and_commit_pinned_payload over a
  // launch-semantics adapter on rollback_guard (re-verifying the
  // installed version is accepted, a lower version is a
  // rollback). Tests inject the test-key seam here.
  std::function<qcore::result<void>(
      const qcore::security::signed_payload_request&)>
      manifest_verifier;
  // Authenticode verifier seam. Empty = the production default:
  // verify_authenticode_file with worker_signer_thumbprint and
  // revocation_store. Tests inject accept/reject here because
  // the test worker is unsigned.
  std::function<qcore::result<void>(const std::filesystem::path&)>
      authenticode_verifier;
  // Host identity secret bytes used to derive the pipe-name
  // suffix deterministically (SHA-256(seed || launch counter),
  // first 16 hex chars) instead of a random suffix. Empty = the
  // per-cycle random suffix. The host passes its DPAPI-protected
  // identity secret; when that secret is unavailable the host
  // passes nothing and the storage degraded note says why.
  std::vector<std::uint8_t> pipe_name_seed;
  // Non-owning; may be null (no supervisor logging then). The
  // channel and transport log through it too.
  qcore::logging::logger* logger = nullptr;
};

// Thread-safe snapshot of the supervisor's state.
struct worker_status {
  worker_state state = worker_state::stopped;
  // Restarts performed since start() (cumulative; the failure
  // budget resets on a stable connection, this counter does not).
  std::uint32_t restart_count = 0;
  // PID of the current worker process; 0 when none is launched.
  std::uint32_t worker_pid = 0;
  // The most recent failure (launch, handshake, disconnect, worker
  // exit), with its real IPC error code. Cleared by start().
  std::optional<qcore::error> last_error;
  // Log lines the supervisor's log sink threw on (counted instead
  // of propagated: logging must never take the pump thread down,
  // and a broken log path must leave evidence, not silence).
  std::uint64_t dropped_log_lines = 0;

  // Degraded means exactly the terminal failed state: the worker
  // is down and will not restart on its own. Transient starting /
  // restarting states are visible through `state` + `last_error`
  // but are not degradation — recovery is already in progress.
  bool degraded() const noexcept {
    return state == worker_state::failed;
  }
};

class worker_supervisor {
 public:
  // Delivered exactly once per call(): ok(payload) with the
  // worker's reply bytes, or err() (peer error mapped by the
  // channel, kIpcTimeout, kIpcNotConnected when the worker died
  // or the supervisor stopped). Runs on the pump thread (see the
  // threading note above for the no-pump-thread case).
  using call_callback =
      std::function<void(qcore::result<std::vector<std::uint8_t>> outcome)>;

  // Validates the options (timeouts/delays must be sane). Does
  // not launch anything — start() does.
  static qcore::result<std::unique_ptr<worker_supervisor>> create(
      worker_supervisor_options options);

  // stop() + join. Safe on a never-started supervisor.
  ~worker_supervisor();

  worker_supervisor(const worker_supervisor&) = delete;
  worker_supervisor& operator=(const worker_supervisor&) = delete;
  worker_supervisor(worker_supervisor&&) = delete;
  worker_supervisor& operator=(worker_supervisor&&) = delete;

  // Resolves the worker executable and pipe name, resets the
  // restart counters, and spawns the pump thread (asynchronous:
  // the first launch proceeds in the background). Returns err()
  // when already started and not terminally failed, when the
  // executable path cannot be derived, or when the thread cannot
  // spawn. After a terminal failed state (or a stop()), start()
  // may be called again for a fresh supervision cycle.
  qcore::result<void> start();

  // Blocks until the supervisor first reaches running, failed, or
  // stopped, or the timeout expires (err kIpcTimeout; the
  // supervisor keeps working in the background either way).
  // err(kInvalidArgument) when never started.
  qcore::result<worker_status> wait_first_outcome(
      std::chrono::milliseconds timeout);

  // Queues one request to the worker. See the threading note for
  // where the callback runs. An empty callback is treated as
  // fire-and-forget (the outcome is dropped).
  void call(std::string type, std::vector<std::uint8_t> payload,
            call_callback callback);

  // Queues the first-frame request with scoped capabilities. Both handles
  // are held until the pump grants them to the same authenticated launch
  // that receives the request. The renderer never supplies either handle.
  struct frame_io {
    std::shared_ptr<qcore::security::unique_file_handle> input;
    std::shared_ptr<qcore::security::unique_file_handle> output;
  };
  void call_first_frame(frame_io io, call_callback callback);

  // Ordered shutdown, bounded: state -> stopping; when connected,
  // a worker.shutdown request with a 2 s grace for the worker to
  // exit cleanly; the channel then closes (in-flight calls fail
  // exactly once with kIpcNotConnected), the transport closes, a
  // still-running worker is terminated, the job handle closes
  // (kill-on-close backstop), and the pump thread joins. Safe to
  // call repeatedly and from any thread except a call() callback
  // (there it only records the stop request and returns err()).
  // D-10: the join is bounded by kStopDeadline — on expiry stop()
  // returns err(kIpcTimeout), the pump thread is detached (it
  // keeps the impl alive through shared ownership and exits at
  // its next stop check), and the worker remains bounded by the
  // job object's kill-on-close.
  //
  // REG-203 sizing (10000 -> 6000): the pump thread's own worst-case exit is
  // kShutdownGrace (2 s) + kTerminateGrace (2 s) = 4 s, so 10 s left 6 s of
  // pure slack inside a teardown whose whole budget is the host watchdog's
  // 15 s. 6 s covers that 4 s and still leaves 2 s for the join itself. The
  // ordered teardown's legitimate worst case is then bounded save (2 s) +
  // this stop (6 s) = 8 s, which leaves 7 s of the 15 s for WebView2 Close,
  // where the genuinely unbounded wait lives (it was 3 s at 10 s).
  // The 15 s is not measured on any machine yet. If a legitimate teardown is
  // ever observed near it, raise the watchdog to 20 s rather than shorten
  // this bound again: it must stay above grace + terminate by construction,
  // and the static_assert in worker_supervisor.cpp enforces that.
  static constexpr std::chrono::milliseconds kStopDeadline{6000};
  // Order 52 / A-02: true only when qcore-host was compiled with
  // QASSIMZ_ALLOW_UNSIGNED_WORKER=ON (development override that
  // skips worker trust checks with a loud UNSIGNED warning). Defined
  // out-of-line in worker_supervisor.cpp so callers observe the
  // library's compiled state rather than their own preprocessor macros.
  static bool allow_unsigned_worker_compiled() noexcept;
  qcore::result<void> stop();

  // Current state snapshot. Safe from any thread.
  worker_status status() const;

  // Test seam: requests currently in flight on the channel
  // (sent, awaiting a reply), as last published by the pump
  // thread. Lets a test prove a request is in flight before
  // calling stop() instead of racing a fixed delay window.
#ifdef QASSIMZ_TESTING
  std::size_t pending_requests_for_test() const;
  // Test seam (D-23): waits until all deferred self-deletions
  // posted by pump-thread ~worker_supervisor() calls have joined
  // their pump threads and destroyed their impls.
  static bool wait_deferred_deletions_for_test(
      std::chrono::milliseconds timeout);
  // Test seam (F-06): failures counted inside deferred_deletions_end
  // (the notify path must never terminate cleanup). Lets a test
  // prove the deferred-deletion cycle ran clean instead of the
  // counter being written and never read.
  static std::uint64_t deferred_notify_error_count_for_test();
  // Test seam (D-24): native handle of the supervisor's job object
  // (opaque void*, non-owning; null when stopped). Kept out of the
  // public worker_status snapshot and out of production builds.
  void* job_handle_for_test() const;
  // Test seam (D-44): overrides the pipe-name argument passed to the
  // child worker without changing the server pipe name, so a test can
  // exercise a real connect timeout deterministically.
  void set_worker_pipe_arg_override_for_test(std::string pipe_arg);
#endif

 private:
  struct impl;
  explicit worker_supervisor(std::unique_ptr<impl> impl);
  // D-10: shared ownership so a stop() that hits its deadline can
  // detach the pump thread without the impl dying under it; the
  // thread's own copy keeps the impl alive until pump_main exits.
  std::shared_ptr<impl> impl_;
};

}  // namespace qcore::host
