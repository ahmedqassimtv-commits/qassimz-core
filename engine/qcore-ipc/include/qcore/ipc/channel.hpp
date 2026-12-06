// qcore::ipc channel — the pure connection state machine (Phase 4,
// Step 1: pure logic, no transport, no I/O, no sleeps).
//
// The channel owns the wire state machine only: handshake, pending
// request table with timeout sweep, heartbeat send/miss counting,
// reconnection backoff + crash-loop stop, and authorization of incoming
// requests. The transport (Step 2: Windows Named Pipes) moves bytes:
// it calls take_outbound() to get what to write and on_bytes_received()
// for what it read, and it drives reconnects through
// on_transport_connected() / on_reconnect_failed().
//
// Time comes from an injected clock_source (never wall-clock sleeps):
// tick() is the only time-driven entry point, and tests drive it with a
// manual clock.
//
// State machine:
//   disconnected --on_transport_connected--> connecting
//     --begin_handshake--> handshaking --valid peer handshake-->
//     connected (both sides sent AND received a valid handshake)
//   connected --miss threshold / transport loss--> reconnecting
//     --backoff elapsed--> retry due --transport reconnect-->
//     connecting ... --attempts exhausted--> closed
//   any state --close()--> closed (terminal; pending requests fail
//   with kIpcNotConnected).
//
// A frame-level protocol violation (request/response/event before the
// handshake, bad token, handshake while connected) closes the channel:
// fail closed, never trust a corrupt stream. The one exception is a
// response with an unknown correlation id (a late response after a
// timeout): it is dropped with a warning and the channel stays up.
//
// Threading contract (Step 2 fix batch): the channel is NOT
// thread-safe. ONE thread — the pump thread — owns every call into
// the channel and its transport: create/connect/begin_handshake/
// send_request/send_event/take_outbound/on_bytes_received/tick/
// on_transport_connected/on_transport_disconnected/
// on_reconnect_failed/cancel_request/close, and destruction. NO
// channel or transport call is safe from any other thread. The
// injected clock and token source are only ever touched from the
// pump thread. Destruction order: destroy the transport BEFORE the
// channel (the transport drives a non-owning channel*). The router
// follows the same pump-thread confinement; the full contract for
// channel, transport and router lives in
// docs/IPC_THREADING_CONTRACT.md.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/ipc/auth.hpp"
#include "qcore/ipc/framing.hpp"
#include "qcore/ipc/protocol.hpp"
#include "qcore/ipc/router.hpp"
#include "qcore/logging.hpp"
#include "qcore/result.hpp"

namespace qcore::ipc {

// Injectable time source for the channel FSM. Production uses
// system_clock_source (std::chrono::steady_clock); tests inject a
// manual clock.
class clock_source {
 public:
  clock_source() = default;
  clock_source(const clock_source&) = delete;
  clock_source& operator=(const clock_source&) = delete;
  clock_source(clock_source&&) = delete;
  clock_source& operator=(clock_source&&) = delete;
  virtual ~clock_source() = default;
  virtual std::chrono::steady_clock::time_point now() const noexcept = 0;
};

class system_clock_source : public clock_source {
 public:
  std::chrono::steady_clock::time_point now() const noexcept override;
};

struct timeout_policy {
  // IPC-03: a peer that connects but never completes the handshake
  // is declared dead after this deadline (kIpcTimeout + channel
  // close) instead of hanging in connecting/handshaking forever.
  std::chrono::milliseconds handshake_timeout{5000};
  std::chrono::milliseconds request_timeout{5000};
  std::chrono::milliseconds heartbeat_interval{1000};
  std::uint32_t heartbeat_miss_threshold{3};
  std::uint32_t reconnect_max_attempts{5};
  std::chrono::milliseconds reconnect_base_delay{100};
  std::chrono::milliseconds reconnect_max_delay{5000};
  // Stability period for flapping protection: a connection must
  // survive this long (measured from the completed handshake) before
  // its reconnect budget is reset. A peer that connects, handshakes
  // and disconnects faster than this keeps consuming budget — see
  // channel::on_transport_disconnected. 0 disables the protection:
  // any completed handshake counts as stable immediately. 5000 ms is
  // the default: five heartbeat intervals, comfortably longer than
  // the 3 s heartbeat-miss detection window (3 x 1000 ms), so a
  // connection that survived it has proven liveness beyond a full
  // miss-detection cycle, while a genuinely recovered peer still
  // regains a fresh budget quickly.
  std::chrono::milliseconds reconnect_stability_period{5000};
};

enum class channel_state : std::uint8_t {
  disconnected,
  connecting,
  handshaking,
  connected,
  reconnecting,
  closed,
};

std::string_view channel_state_name(channel_state state);

struct channel_options {
  ipc_options limits;
  // IPC-12: inbound frame rate limit (token bucket: burst capacity
  // equals one second of budget). Frames over the limit are dropped
  // and counted (rate_limited_frames()), never processed; the
  // channel stays up. 0 disables the limit.
  std::uint32_t max_inbound_frames_per_second{10000};
  timeout_policy timeouts;
  // Role of the PEER (authorizes its incoming requests).
  role peer_role = role::worker;
  // Optional PID the peer must have. Step 2 binds it via
  // GetNamedPipeClientProcessId; unset in Step 1.
  std::optional<std::uint32_t> expected_peer_pid;
};

qcore::result<void> validate_channel_options(const channel_options& options);

namespace detail {

// Pure probe for the next free correlation id — the test seam for
// channel::next_free_id() (see below): starting at `start`, returns
// the first id for which `is_occupied` is false, probing at most
// `max_probes` consecutive ids. The sequence wraps UINT64_MAX -> 1
// and never emits 0 (reserved). Returns 0 when no free id was found
// within the probe budget; the caller fails closed.
// The probe is a template so the channel can pass a lambda over its
// pending table without materialising a set: send_request() is the
// only caller, and the public API cannot reach the skip branch any
// other way (ids are channel-generated, monotonic from 1 — a busy id
// is only reachable on u64 wraparound). See
// ChannelIds.NextFreeIdSkipsBusyId for the proof. The companion seam
// for the REAL send_request proof is set_next_id_for_test() below:
// it positions the counter so a test can drive send_request with a
// busy id (ChannelIds.SendRequestSkipsBusyId).
template <typename IsOccupied>
std::uint64_t next_free_id_from(std::uint64_t start,
                                IsOccupied is_occupied,
                                std::size_t max_probes) {
  std::uint64_t id = (start == 0) ? 1 : start;
  for (std::size_t probes = 0; probes < max_probes; ++probes) {
    if (!is_occupied(id)) {
      return id;
    }
    id = (id == UINT64_MAX) ? 1 : id + 1;
  }
  return 0;
}

}  // namespace detail

class channel {
 public:
  // Delivered when a request completes: ok(envelope) for a success
  // response, err() for timeout / disconnect / protocol failure.
  using response_callback = std::function<void(
      std::uint64_t correlation_id, qcore::result<envelope> outcome)>;

  // Validates the options and the injected dependencies. `router` is
  // non-owning and may be null (requests then answer "unknown_type").
  // `logger` is non-owning and may be null (no logging then). A null
  // clock, token source or response callback returns err()
  // (kInvalidArgument). A null authorizer is replaced with a
  // default_authorizer with an empty worker allowlist.
  static qcore::result<std::unique_ptr<channel>> create(
      channel_options options, std::shared_ptr<clock_source> clock,
      std::shared_ptr<token_source> tokens,
      std::shared_ptr<authorizer> authorizer, router* router,
      response_callback on_response,
      qcore::logging::logger* logger = nullptr);

  // The destructor drops any still-pending requests SILENTLY: it does
  // NOT invoke the response callback. Invoking user callbacks from a
  // destructor is unsafe by construction — the callback may touch
  // state its owner already destroyed (ASan proved it: an endpoint
  // that destroys its response map before the channel gets a
  // heap-use-after-free when the destructor fires the callbacks).
  // close() is the ONLY path that delivers failure notifications for
  // still-pending requests, so close() MUST be called before
  // destroying the channel whenever those notifications are needed.
  // Destroying a channel with pending requests and no prior close()
  // silently drops them — that is the contract, not a bug.
  ~channel();

  channel(const channel&) = delete;
  channel& operator=(const channel&) = delete;
  channel(channel&&) = delete;
  channel& operator=(channel&&) = delete;

  channel_state state() const noexcept { return state_; }

  // Transport notification: the pipe connected (fresh or
  // re-established). disconnected/reconnecting -> connecting. Any
  // other state returns err() (kInvalidArgument); closed is terminal.
  qcore::result<void> on_transport_connected();

  // Transport notification: the pipe broke. Any non-closed state ->
  // reconnecting (or closed when reconnect is disabled: max attempts
  // 0). Pending requests fail with kIpcNotConnected.
  void on_transport_disconnected() noexcept;

  // Transport notification: a reconnect attempt failed (pipe connect
  // refused). Schedules the next backoff step; when the attempt budget
  // is exhausted the channel closes (crash-loop stop).
  void on_reconnect_failed() noexcept;

  // Starts the handshake: generates the session token and queues the
  // handshake frame. connecting -> handshaking.
  qcore::result<void> begin_handshake();

  // Validates the peer PID learned by the transport (Step 2). When no
  // expected PID is set, any PID is accepted. Returns err()
  // (kIpcPeerMismatch) on a mismatch.
  qcore::result<void> validate_peer_pid(std::uint32_t pid) const;

  // Cancels one pending request: the entry is removed and its response
  // callback fires exactly once with err() (kIpcCancelled). A late
  // response for the id afterwards is dropped (unknown id) and the
  // channel stays up. An id with no pending request returns err()
  // (kNotFound). The error outcome is built BEFORE the entry is
  // erased, so a failed allocation leaves the request pending and the
  // caller may retry.
  qcore::result<void> cancel_request(std::uint64_t id);

  // Sends a request; returns the correlation id. Requires connected;
  // otherwise err() (kIpcNotConnected). An oversize payload returns
  // err() (kIpcFrameTooLarge) and registers nothing. A full pending
  // table returns err() (kIpcTooManyPending); a full outbound queue
  // returns err() (kIpcOutboundFull); neither registers anything.
  // Correlation ids are unique across the pending table: the id is
  // advanced past any still-pending id (only reachable on u64
  // wraparound), so the channel never holds two entries with the
  // same id. APPROVED DECISION (Step 2 fix batch): a duplicate id is
  // resolved by allocating the next free id, NOT by failing the
  // request — the caller never supplies an id (send_request generates
  // it), so rejecting would punish the caller for an id the channel
  // itself generated. The probe is detail::next_free_id_from; see
  // ChannelIds.NextFreeIdSkipsBusyId for the probe-level proof, and
  // ChannelIds.SendRequestSkipsBusyId for the real send_request()
  // proof (driven through the test-only seam set_next_id_for_test()).
  qcore::result<std::uint64_t> send_request(
      std::string type, std::vector<std::uint8_t> payload);

  // Sends a one-way event (id 0). Requires connected.
  qcore::result<void> send_event(std::string type,
                                 std::vector<std::uint8_t> payload);

  // Bytes the transport must write (drains the outbound queue).
  std::vector<std::uint8_t> take_outbound();
  bool has_outbound() const noexcept { return !outbound_.empty(); }
  // Queued outbound bytes (bounded by limits.max_outbound_bytes).
  std::size_t outbound_bytes() const noexcept { return outbound_.size(); }

  // Bytes read from the peer. Decodes frames and processes them in
  // order. A structural violation returns err() and closes the
  // channel.
  qcore::result<void> on_bytes_received(const std::uint8_t* data,
                                        std::size_t size);

  // Time-driven maintenance: request timeout sweep, heartbeat send,
  // heartbeat miss counting (-> reconnecting), reconnect backoff
  // expiry. Never throws; user callbacks are invoked best-effort.
  void tick() noexcept;

  // Graceful close: fails pending requests with kIpcNotConnected and
  // moves to closed. Idempotent. This is the ONLY path that delivers
  // failure notifications for still-pending requests — call it
  // explicitly before destroying the channel when those notifications
  // are needed (the destructor drops them silently, see ~channel()).
  // Concretely: close() MUST be called before destruction whenever
  // the caller needs to know that its pending requests failed;
  // destroying the channel without it silently drops them.
  void close() noexcept;

  // Introspection (tests + the Step 2 transport).
  std::uint64_t next_correlation_id() const noexcept { return next_id_; }
#ifdef QASSIMZ_TESTING
  // TEST ONLY — positions the next correlation id. Production code
  // must never call this: it breaks the monotonic-id invariant by
  // design (the counter normally only advances past issued ids).
  // Exists solely so ChannelIds.SendRequestSkipsBusyId can drive the
  // REAL send_request() with a busy id: through the public API the
  // counter is monotonic, so without this seam the skip branch is
  // only reachable on u64 wraparound. The value is used verbatim as
  // the next probe start (0 means 1, like the probe). Gated behind
  // QASSIMZ_TESTING (defined for test targets only, see
  // qassimz_configure_test_target) so the shipped surface does not
  // carry the seam.
  void set_next_id_for_test(std::uint64_t id) noexcept { next_id_ = id; }
  // TEST ONLY — D-32 proof seam: reports whether the stored session
  // token is engaged. The wipe itself (zeroing bytes) is not
  // observable through the public API, so without this seam the
  // D-32 test passes even with the wipe removed. The debug-build
  // assertion inside the wipe covers the bytes-are-zero half.
  bool test_session_token_engaged() const noexcept {
    return session_token_.has_value();
  }
#endif
  std::size_t pending_count() const noexcept { return pending_.size(); }
  std::uint32_t heartbeat_misses() const noexcept {
    return heartbeat_misses_;
  }
  std::uint32_t reconnect_attempts() const noexcept {
    return reconnect_attempts_;
  }
  std::uint32_t consecutive_failures() const noexcept {
    return consecutive_failures_;
  }
  bool reconnect_due() const noexcept { return reconnect_due_; }
  // IPC-11: outbound bytes discarded because the connection ended
  // before they could be sent (cumulative over the channel's life).
  std::uint64_t dropped_outbound_bytes() const noexcept {
    return dropped_outbound_bytes_;
  }
  // F-10: accounts bytes the transport drained via take_outbound()
  // but then failed to write (write failure, pipe teardown). The
  // transport reports the exact undelivered remainder here so the
  // loss is counted and logged exactly like a queue drop; without
  // this, bytes that left the queue vanished from the metric.
  void account_dropped_outbound(std::size_t bytes, const char* why) noexcept;
  // IPC-12: inbound frames dropped by the rate limiter.
  std::uint64_t rate_limited_frames() const noexcept {
    return rate_limited_frames_;
  }
  bool handshake_complete() const noexcept { return handshake_complete_; }
  // Backoff for attempt N (0-based): base * 2^N, capped at max delay.
  // Pure and saturating: safe for any attempt count.
  std::chrono::milliseconds reconnect_delay_for_attempt(
      std::uint32_t attempt) const noexcept;

 private:
  struct pending_request {
    std::chrono::steady_clock::time_point deadline;
    // IPC-09: the request type, matched against the response type
    // when the reply arrives.
    std::string request_type;
  };

  channel(channel_options options, std::shared_ptr<clock_source> clock,
          std::shared_ptr<token_source> tokens,
          std::shared_ptr<authorizer> authorizer, router* router,
          response_callback on_response, qcore::logging::logger* logger);

  qcore::result<void> queue_frame(const envelope& message);
  // IPC-11: clears outbound_, accounting + logging any dropped bytes.
  void drop_outbound(const char* why) noexcept;
  // IPC-12: token-bucket admission for one inbound frame.
  bool admit_inbound_frame() noexcept;
  void fail_pending(const qcore::error& error) noexcept;
  // Next correlation id not currently pending. The pending table is
  // bounded (limits.max_pending_requests <= hard cap), so a free id
  // always exists within pending_.size() + 1 probes. The probe itself
  // is detail::next_free_id_from (test seam); this wrapper only binds
  // it to the pending table. Returns 0 when the probe budget is
  // exhausted (unreachable); send_request() fails closed on 0.
  std::uint64_t next_free_id();
  // True when the reconnect budget is exhausted: either the failed
  // reconnect attempts or the consecutive failures (failed attempts
  // PLUS fast disconnects — see on_transport_disconnected) reached
  // reconnect_max_attempts.
  bool reconnect_budget_exhausted() const noexcept;
  void enter_reconnecting() noexcept;
  void invoke_response(std::uint64_t id,
                       qcore::result<envelope> outcome) noexcept;
  void log_frame(std::string_view direction, const envelope& message,
                 std::string_view what) noexcept;
  qcore::result<void> process_envelope(const envelope& message);
  qcore::result<void> process_handshake(const envelope& message);
  qcore::result<void> process_request(const envelope& message);
  qcore::result<void> process_response(const envelope& message);
  qcore::result<void> process_event(const envelope& message);
  qcore::result<void> process_heartbeat(const envelope& message);

  channel_options options_;
  std::shared_ptr<clock_source> clock_;
  std::shared_ptr<token_source> tokens_;
  std::shared_ptr<authorizer> authorizer_;
  router* router_;  // non-owning, may be null
  response_callback on_response_;
  qcore::logging::logger* logger_;  // non-owning, may be null

  channel_state state_ = channel_state::disconnected;
  frame_decoder decoder_;
  std::vector<std::uint8_t> outbound_;
  std::map<std::uint64_t, pending_request> pending_;
  std::uint64_t next_id_ = 1;

  bool handshake_sent_ = false;
  bool handshake_received_ = false;
  bool handshake_complete_ = false;
  std::optional<session_token> session_token_;

  std::chrono::steady_clock::time_point last_peer_activity_{};
  std::chrono::steady_clock::time_point next_heartbeat_send_{};
  std::chrono::steady_clock::time_point next_miss_check_{};
  std::uint32_t heartbeat_misses_ = 0;

  std::uint32_t reconnect_attempts_ = 0;
  std::uint32_t consecutive_failures_ = 0;
  // When the current connection became healthy (handshake completed).
  // Unset while no connection is established: a disconnect before the
  // handshake completed is never stable. Used by
  // on_transport_disconnected() for the flapping protection — the
  // budget is only reset once a connection survived
  // timeouts.reconnect_stability_period.
  std::optional<std::chrono::steady_clock::time_point> connected_since_;
  // IPC-03: armed on transport connect, disarmed when the handshake
  // completes (or the connection ends).
  std::optional<std::chrono::steady_clock::time_point> handshake_deadline_;
  std::uint64_t dropped_outbound_bytes_ = 0;
  std::uint64_t rate_limited_frames_ = 0;
  // IPC-12 token bucket (frames): refilled from the channel clock.
  double rate_bucket_tokens_ = 0.0;
  std::optional<std::chrono::steady_clock::time_point> rate_bucket_last_;
  bool reconnect_due_ = false;
  std::chrono::steady_clock::time_point next_retry_time_{};
};

}  // namespace qcore::ipc
