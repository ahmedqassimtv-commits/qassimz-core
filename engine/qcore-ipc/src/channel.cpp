// qcore::ipc channel implementation (Phase 4, Step 1: pure logic).
#include "qcore/ipc/channel.hpp"

#include <utility>

#include "detail/ipc_log.hpp"
#include "qcore/error.hpp"
#include "qcore/security/secret_buffer.hpp"

namespace qcore::ipc {
namespace {

constexpr const char* kLogSource = "qcore.ipc";

qcore::error ipc_error(int code, const std::string& message) {
  return qcore::make_error(code, message, "qcore.ipc");
}

// D-32: wipe the session token's bytes before the optional drops
// them, so the secret does not linger in freed/plain memory for
// the process lifetime.
void wipe_session_token(std::optional<session_token>& token) noexcept {
  if (token.has_value()) {
    qcore::security::secure_zero(token->data(), token->size());
#ifndef NDEBUG
    // D-32 proof (debug builds): the wipe must leave zeroed bytes,
    // not merely a disengaged optional. Paired with the
    // test_session_token_engaged seam, removing this wipe fails
    // the D-32 test instead of passing silently.
    for (const std::uint8_t byte : *token) {
      QCORE_VERIFY(byte == 0);
    }
#endif
    token.reset();
  }
}

std::string_view kind_name(message_kind kind) {
  switch (kind) {
    case message_kind::handshake:
      return "handshake";
    case message_kind::request:
      return "request";
    case message_kind::response:
      return "response";
    case message_kind::event:
      return "event";
    case message_kind::heartbeat:
      return "heartbeat";
  }
  return "unknown";
}

// Maps an error-response code string back to its numeric code.
int code_for_string(std::string_view code) {
  if (code == kCodeUnknownType) {
    return errors::kIpcUnknownType;
  }
  if (code == kCodeBadPayload) {
    return errors::kIpcBadPayload;
  }
  if (code == kCodeHandlerFailed) {
    return errors::kIpcHandlerFailed;
  }
  if (code == kCodeUnauthorized) {
    return errors::kIpcUnauthorized;
  }
  if (code == kCodeTimeout) {
    return errors::kIpcTimeout;
  }
  if (code == kCodeHandshakeRequired) {
    return errors::kIpcHandshakeRequired;
  }
  if (code == kCodeNotConnected) {
    return errors::kIpcNotConnected;
  }
  if (code == kCodeCancelled) {
    return errors::kIpcCancelled;
  }
  if (code == kCodeTooManyPending) {
    return errors::kIpcTooManyPending;
  }
  if (code == kCodeOutboundFull) {
    return errors::kIpcOutboundFull;
  }
  if (code == kCodeTransportError) {
    return errors::kIpcTransportError;
  }
  return errors::kIpcHandlerFailed;
}

envelope make_error_response(const envelope& request, std::string_view code) {
  envelope response;
  response.kind = message_kind::response;
  response.flags = kFlagError;
  response.correlation_id = request.correlation_id;
  response.type = request.type;
  response.payload.assign(code.begin(), code.end());
  return response;
}

}  // namespace

std::chrono::steady_clock::time_point system_clock_source::now()
    const noexcept {
  return std::chrono::steady_clock::now();
}

std::string_view channel_state_name(channel_state state) {
  switch (state) {
    case channel_state::disconnected:
      return "disconnected";
    case channel_state::connecting:
      return "connecting";
    case channel_state::handshaking:
      return "handshaking";
    case channel_state::connected:
      return "connected";
    case channel_state::reconnecting:
      return "reconnecting";
    case channel_state::closed:
      return "closed";
  }
  return "unknown";
}

qcore::result<void> validate_channel_options(const channel_options& options) {
  // Non-const: the error path returns it, and a const local would
  // prevent the automatic move (performance-no-automatic-move).
  auto limits_ok = validate_ipc_options(options.limits);
  if (!limits_ok.has_value()) {
    return limits_ok;
  }
  const timeout_policy& timeouts = options.timeouts;
  if (timeouts.handshake_timeout.count() <= 0) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument, "handshake_timeout must be > 0"));
  }
  if (timeouts.request_timeout.count() <= 0) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument, "request_timeout must be > 0"));
  }
  if (timeouts.heartbeat_interval.count() <= 0) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument, "heartbeat_interval must be > 0"));
  }
  if (timeouts.heartbeat_miss_threshold == 0) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument,
        "heartbeat_miss_threshold must be >= 1"));
  }
  if (timeouts.reconnect_base_delay.count() <= 0) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument,
        "reconnect_base_delay must be > 0"));
  }
  if (timeouts.reconnect_max_delay < timeouts.reconnect_base_delay) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument,
        "reconnect_max_delay must be >= reconnect_base_delay"));
  }
  if (options.timeouts.reconnect_stability_period.count() < 0) {
    return qcore::result<void>::err(
        ipc_error(qcore::errors::kInvalidArgument,
                  "reconnect_stability_period must be >= 0"));
  }
  return qcore::result<void>::ok();
}

qcore::result<std::unique_ptr<channel>> channel::create(
    channel_options options, std::shared_ptr<clock_source> clock,
    std::shared_ptr<token_source> tokens,
    std::shared_ptr<authorizer> authorizer, router* router,
    response_callback on_response, qcore::logging::logger* logger) {
  const auto options_ok = validate_channel_options(options);
  if (!options_ok.has_value()) {
    return qcore::result<std::unique_ptr<channel>>::err(options_ok.error());
  }
  if (clock == nullptr) {
    return qcore::result<std::unique_ptr<channel>>::err(ipc_error(
        qcore::errors::kInvalidArgument, "clock must not be null"));
  }
  if (tokens == nullptr) {
    return qcore::result<std::unique_ptr<channel>>::err(ipc_error(
        qcore::errors::kInvalidArgument, "token source must not be null"));
  }
  if (!on_response) {
    return qcore::result<std::unique_ptr<channel>>::err(ipc_error(
        qcore::errors::kInvalidArgument,
        "response callback must not be empty"));
  }
  if (authorizer == nullptr) {
    // No authorizer supplied: deny the worker everything by default
    // (fail closed), allow the host everything.
    authorizer = std::make_shared<default_authorizer>();
  }
  return qcore::result<std::unique_ptr<channel>>::ok(
      // channel_options is trivially copyable: std::move would have no
      // effect on it (performance-move-const-arg), so pass it plainly.
      std::unique_ptr<channel>(new channel(
          options, std::move(clock), std::move(tokens),
          std::move(authorizer), router, std::move(on_response), logger)));
}

channel::channel(channel_options options, std::shared_ptr<clock_source> clock,
                 std::shared_ptr<token_source> tokens,
                 std::shared_ptr<authorizer> authorizer, router* router,
                 response_callback on_response,
                 qcore::logging::logger* logger)
    : options_(options),
      clock_(std::move(clock)),
      tokens_(std::move(tokens)),
      authorizer_(std::move(authorizer)),
      router_(router),
      on_response_(std::move(on_response)),
      logger_(logger),
      decoder_(options_.limits) {}

channel::~channel() {
  // Never invoke user callbacks from the destructor: the callback may
  // touch state its owner already destroyed (ASan heap-use-after-free,
  // Step 2: an endpoint that destroys its response map before the
  // channel). Pending requests are dropped silently here; the state is
  // still marked closed and the queues are cleared, so no further work
  // happens. Call close() explicitly before destroying the channel to
  // receive the failure notifications.
  state_ = channel_state::closed;
  pending_.clear();
  outbound_.clear();
  // D-32: the session token must not outlive the channel in plain
  // memory; wipe it on destruction (secret_buffer semantics at
  // every exit, applied to the member this TU owns).
  wipe_session_token(session_token_);
}

qcore::result<void> channel::on_transport_connected() {
  if (state_ == channel_state::closed) {
    return qcore::result<void>::err(
        ipc_error(qcore::errors::kInvalidArgument, "channel is closed"));
  }
  if (state_ != channel_state::disconnected &&
      state_ != channel_state::reconnecting) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument,
        "transport already connected for this channel"));
  }
  handshake_sent_ = false;
  handshake_received_ = false;
  handshake_complete_ = false;
  reconnect_due_ = false;
  // A new connection starts with a clean decoder: stale partial bytes
  // from the previous stream must never pollute the new one.
  decoder_.reset();
  connected_since_.reset();
  // IPC-03: arm the handshake deadline for this connection.
  handshake_deadline_ = clock_->now() + options_.timeouts.handshake_timeout;
  state_ = channel_state::connecting;
  return qcore::result<void>::ok();
}

void channel::on_transport_disconnected() noexcept {
  try {
    if (state_ == channel_state::closed) {
      return;
    }
    // Stale partial bytes from the dead connection must never pollute
    // the next one: drop whatever the decoder buffered.
    decoder_.reset();
    fail_pending(ipc_error(errors::kIpcNotConnected,
                           "transport disconnected"));
    if (options_.timeouts.reconnect_max_attempts == 0) {
      // Reconnect disabled: a disconnect is terminal.
      state_ = channel_state::closed;
      drop_outbound("disconnect-terminal");
      wipe_session_token(session_token_);
      return;
    }
    // Flapping protection (Step 2 fix batch): the reconnect budget is
    // only reset after a STABLE connection. A connection that survived
    // the stability period resets both counters; anything else — a
    // fast disconnect, or a disconnect before the handshake completed
    // — consumes budget (consecutive_failures_++). A peer that
    // connects, handshakes and immediately disconnects in a loop
    // therefore exhausts the budget and the channel closes, instead
    // of flapping forever. Stability is measured in time since the
    // handshake completed, not in traffic: a peer that connects and
    // then goes silent is declared dead by the heartbeat-miss check
    // (3 s) before it can ever become stable, so repeated
    // silent-connect cycles exhaust the budget too.
    const bool had_connection =
        state_ == channel_state::connecting ||
        state_ == channel_state::handshaking ||
        state_ == channel_state::connected;
    if (had_connection) {
      const auto now = clock_->now();
      const bool stable =
          connected_since_.has_value() &&
          (now - connected_since_.value() >=
           options_.timeouts.reconnect_stability_period);
      connected_since_.reset();
      handshake_deadline_.reset();
      // IPC-12: rotate the session token per connection — the next
      // handshake fetches a fresh token from the token source
      // instead of reusing this session's. D-32: wipe the bytes
      // before dropping the optional.
      wipe_session_token(session_token_);
      if (stable) {
        reconnect_attempts_ = 0;
        consecutive_failures_ = 0;
      } else {
        ++consecutive_failures_;
      }
      if (reconnect_budget_exhausted()) {
        detail::log_best_effort_noexcept([this] {
          if (logger_ != nullptr) {
            logger_->error("ipc: reconnect exhausted", kLogSource,
                           {{"attempts",
                             std::to_string(reconnect_attempts_)},
                            {"consecutive_failures",
                             std::to_string(consecutive_failures_)}});
          }
        });
        state_ = channel_state::closed;
        drop_outbound("reconnect-exhausted");
        return;
      }
    }
    enter_reconnecting();
  } catch (...) {
    detail::log_best_effort_noexcept([this] {
      if (logger_ != nullptr) {
        logger_->error("ipc: disconnect handling failed", kLogSource);
      }
    });
  }
}

void channel::on_reconnect_failed() noexcept {
  try {
    if (state_ != channel_state::reconnecting) {
      return;
    }
    ++reconnect_attempts_;
    ++consecutive_failures_;
    reconnect_due_ = false;
    next_retry_time_ =
        clock_->now() + reconnect_delay_for_attempt(reconnect_attempts_);
    if (reconnect_budget_exhausted()) {
      // Crash-loop stop: the budget is exhausted — report and close
      // instead of retrying forever.
      detail::log_best_effort_noexcept([this] {
        if (logger_ != nullptr) {
          logger_->error("ipc: reconnect exhausted", kLogSource,
                         {{"attempts", std::to_string(reconnect_attempts_)},
                          {"consecutive_failures",
                           std::to_string(consecutive_failures_)}});
        }
      });
      state_ = channel_state::closed;
      drop_outbound("reconnect-exhausted");
    }
  } catch (...) {
    detail::log_best_effort_noexcept([this] {
      if (logger_ != nullptr) {
        logger_->error("ipc: reconnect-failure handling failed", kLogSource);
      }
    });
  }
}

qcore::result<void> channel::begin_handshake() {
  if (state_ != channel_state::connecting) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument,
        "begin_handshake needs the connecting state"));
  }
  if (!session_token_.has_value()) {
    auto token = tokens_->next_token();
    if (!token.has_value()) {
      return qcore::result<void>::err(token.error());
    }
    session_token fetched = std::move(token).take_value();
    session_token_ = fetched;
    // D-46: wipe the by-value copy this call owns with secure_zero
    // (via wipe_session_token — non-deletable stores), and
    // overwrite the result's own storage as best-effort so that
    // copy does not stay live in the dead result object either.
    wipe_session_token(fetched);
    token = qcore::result<session_token>::ok(session_token{});
  }
  envelope handshake;
  handshake.kind = message_kind::handshake;
  handshake.flags = 0;
  handshake.correlation_id = kReservedCorrelationId;
  handshake.type = std::string(kHandshakeType);
  handshake.payload.assign(session_token_->begin(), session_token_->end());
  // Non-const: the error path returns it, and a const local would
  // prevent the automatic move (performance-no-automatic-move).
  auto queued = queue_frame(handshake);
  // D-46: the payload copy is consumed by queue_frame (success) or
  // dead (failure) — wipe it either way instead of letting the
  // vector's buffer die unzeroed.
  qcore::security::secure_zero(handshake.payload.data(),
                               handshake.payload.size());
  if (!queued.has_value()) {
    return queued;
  }
  handshake_sent_ = true;
  state_ = channel_state::handshaking;
  return qcore::result<void>::ok();
}

qcore::result<void> channel::validate_peer_pid(std::uint32_t pid) const {
  if (!options_.expected_peer_pid.has_value()) {
    return qcore::result<void>::ok();
  }
  if (pid != options_.expected_peer_pid.value()) {
    return qcore::result<void>::err(ipc_error(errors::kIpcPeerMismatch,
                                              "peer PID does not match"));
  }
  return qcore::result<void>::ok();
}

qcore::result<void> channel::cancel_request(std::uint64_t id) {
  const auto found = pending_.find(id);
  if (found == pending_.end()) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kNotFound, "no pending request with that id"));
  }
  // Build the outcome BEFORE erasing: if the error construction
  // throws (allocation), the entry stays pending and the caller may
  // retry; the callback still fires exactly once per cancellation.
  auto outcome = qcore::result<envelope>::err(
      ipc_error(errors::kIpcCancelled, "request cancelled"));
  pending_.erase(found);
  invoke_response(id, std::move(outcome));
  return qcore::result<void>::ok();
}

std::uint64_t channel::next_free_id() {
  // The probe lives in detail::next_free_id_from (test seam): it
  // returns 0 when no free id exists within the probe budget
  // (unreachable — the table is bounded, so pending_.size() + 1
  // probes always find one); send_request() fails closed on 0.
  return detail::next_free_id_from(
      next_id_,
      [this](std::uint64_t candidate) {
        return pending_.find(candidate) != pending_.end();
      },
      pending_.size() + 1);
}

bool channel::reconnect_budget_exhausted() const noexcept {
  return reconnect_attempts_ >= options_.timeouts.reconnect_max_attempts ||
         consecutive_failures_ >= options_.timeouts.reconnect_max_attempts;
}

qcore::result<std::uint64_t> channel::send_request(
    std::string type, std::vector<std::uint8_t> payload) {
  if (state_ != channel_state::connected) {
    return qcore::result<std::uint64_t>::err(
        ipc_error(errors::kIpcNotConnected, "channel is not connected"));
  }
  if (type.empty() || type.size() > kMaxTypeLength) {
    return qcore::result<std::uint64_t>::err(ipc_error(
        qcore::errors::kInvalidArgument, "type must be 1..128 bytes"));
  }
  if (pending_.size() >= options_.limits.max_pending_requests) {
    return qcore::result<std::uint64_t>::err(ipc_error(
        errors::kIpcTooManyPending, "pending request table is full"));
  }
  const std::uint64_t id = next_free_id();
  if (id == kReservedCorrelationId ||
      pending_.find(id) != pending_.end()) {
    // Unreachable: next_free_id() probes pending_.size() + 1 ids and
    // the table is bounded, so a free id always exists. Fail closed
    // rather than ever holding two entries with the same id (or the
    // reserved id 0).
    return qcore::result<std::uint64_t>::err(
        ipc_error(qcore::errors::kInternal, "no free correlation id"));
  }
  envelope request;
  request.kind = message_kind::request;
  request.flags = 0;
  request.correlation_id = id;
  request.type = std::move(type);
  request.payload = std::move(payload);
  const auto queued = queue_frame(request);
  if (!queued.has_value()) {
    return qcore::result<std::uint64_t>::err(queued.error());
  }
  // Registered only after the frame encoded successfully: a failed
  // encode (oversize payload) must not leak a pending entry.
  pending_.emplace(id, pending_request{clock_->now() +
                                           options_.timeouts.request_timeout,
                                       request.type});
  // Correlation ids are monotonic from 1; 0 is reserved. The u64 wrap
  // is unreachable in practice (2^64 requests), but never emit id 0.
  next_id_ = (id == UINT64_MAX) ? 1 : id + 1;
  return qcore::result<std::uint64_t>::ok(id);
}

qcore::result<void> channel::send_event(
    std::string type, std::vector<std::uint8_t> payload) {
  if (state_ != channel_state::connected) {
    return qcore::result<void>::err(
        ipc_error(errors::kIpcNotConnected, "channel is not connected"));
  }
  if (type.empty() || type.size() > kMaxTypeLength) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument, "type must be 1..128 bytes"));
  }
  envelope event;
  event.kind = message_kind::event;
  event.flags = 0;
  event.correlation_id = kReservedCorrelationId;
  event.type = std::move(type);
  event.payload = std::move(payload);
  return queue_frame(event);
}

std::vector<std::uint8_t> channel::take_outbound() {
  std::vector<std::uint8_t> out = std::move(outbound_);
  outbound_.clear();
  return out;
}

qcore::result<void> channel::on_bytes_received(const std::uint8_t* data,
                                               std::size_t size) {
  if (size > 0 && data == nullptr) {
    return qcore::result<void>::err(
        ipc_error(qcore::errors::kInvalidArgument, "data is null"));
  }
  auto decoded = decoder_.feed(data, size);
  if (!decoded.has_value()) {
    // Structural violation: the stream is corrupt — fail closed.
    close();
    return qcore::result<void>::err(decoded.error());
  }
  for (const envelope& message : decoded.value()) {
    // IPC-12 reentrancy: a response/event callback may have closed
    // the channel while handling the previous envelope — stop
    // processing the rest of this batch instead of feeding frames
    // into a closed channel.
    if (state_ == channel_state::closed) {
      break;
    }
    // IPC-12 rate limit: over-limit inbound frames are dropped and
    // counted, never processed.
    if (!admit_inbound_frame()) {
      ++rate_limited_frames_;
      detail::log_best_effort_noexcept([this, &message] {
        if (logger_ != nullptr) {
          logger_->warning("ipc: inbound frame rate-limited", kLogSource,
                           {{"type", message.type},
                            {"dropped_total",
                             std::to_string(rate_limited_frames_)}});
        }
      });
      continue;
    }
    const bool was_connected = (state_ == channel_state::connected);
    const auto processed = process_envelope(message);
    if (!processed.has_value()) {
      // Frame-level protocol violation: fail closed.
      close();
      return processed;
    }
    log_frame("in", message, "received");
    if (was_connected && state_ == channel_state::connected) {
      // Any valid frame is liveness: reset the miss counter.
      const auto now = clock_->now();
      last_peer_activity_ = now;
      heartbeat_misses_ = 0;
      next_miss_check_ = now + options_.timeouts.heartbeat_interval;
    }
  }
  return qcore::result<void>::ok();
}

bool channel::admit_inbound_frame() noexcept {
  const std::uint32_t rate = options_.max_inbound_frames_per_second;
  if (rate == 0) {
    return true;
  }
  const auto now = clock_->now();
  if (!rate_bucket_last_.has_value()) {
    rate_bucket_last_ = now;
    rate_bucket_tokens_ = static_cast<double>(rate);
  }
  const double elapsed_seconds =
      std::chrono::duration<double>(now - *rate_bucket_last_).count();
  if (elapsed_seconds > 0.0) {
    rate_bucket_tokens_ =
        std::min(static_cast<double>(rate),
                 rate_bucket_tokens_ + elapsed_seconds * rate);
    rate_bucket_last_ = now;
  }
  if (rate_bucket_tokens_ >= 1.0) {
    rate_bucket_tokens_ -= 1.0;
    return true;
  }
  return false;
}

void channel::tick() noexcept {
  try {
    const auto now = clock_->now();
    // IPC-03: a peer that connects and then stays silent (or never
    // answers our handshake) must not hold the channel in
    // connecting/handshaking forever: at the deadline the pending
    // work fails with kIpcTimeout and the channel closes.
    if ((state_ == channel_state::connecting ||
         state_ == channel_state::handshaking) &&
        handshake_deadline_.has_value() && now >= handshake_deadline_.value()) {
      detail::log_best_effort_noexcept([this] {
        if (logger_ != nullptr) {
          logger_->warning("ipc: handshake timed out", kLogSource);
        }
      });
      handshake_deadline_.reset();
      fail_pending(ipc_error(errors::kIpcTimeout, "handshake timed out"));
      close();
      return;
    }
    if (state_ == channel_state::connected) {
      // 1. Request timeout sweep: expired pendings fail with kIpcTimeout.
      std::vector<std::uint64_t> expired;
      for (const auto& [id, pending] : pending_) {
        if (now >= pending.deadline) {
          expired.push_back(id);
        }
      }
      for (const std::uint64_t id : expired) {
        // IPC-12 reentrancy: a callback from an earlier timeout in
        // this sweep may have cancelled or closed (fail_pending
        // drains the table) — only fire for ids still pending, so
        // every callback fires exactly once.
        if (pending_.erase(id) == 0) {
          continue;
        }
        invoke_response(id, qcore::result<envelope>::err(ipc_error(
                                errors::kIpcTimeout, "request timed out")));
      }
      // A timeout callback may have closed or disconnected the channel;
      // do not queue heartbeats or count misses on a dead channel.
      if (state_ != channel_state::connected) {
        return;
      }
      // 2. Heartbeat send when due.
      if (now >= next_heartbeat_send_) {
        envelope heartbeat;
        heartbeat.kind = message_kind::heartbeat;
        heartbeat.flags = 0;
        heartbeat.correlation_id = kReservedCorrelationId;
        heartbeat.type = std::string(kHeartbeatType);
        const auto queued = queue_frame(heartbeat);
        if (!queued.has_value()) {
          detail::log_best_effort_noexcept([this] {
            if (logger_ != nullptr) {
              logger_->warning("ipc: heartbeat queue failed", kLogSource);
            }
          });
        }
        next_heartbeat_send_ = now + options_.timeouts.heartbeat_interval;
      }
      // 3. Heartbeat miss counting: one miss per silent interval.
      if (now >= next_miss_check_) {
        ++heartbeat_misses_;
        next_miss_check_ = now + options_.timeouts.heartbeat_interval;
        if (heartbeat_misses_ >=
            options_.timeouts.heartbeat_miss_threshold) {
          detail::log_best_effort_noexcept([this] {
            if (logger_ != nullptr) {
              logger_->warning("ipc: heartbeat miss threshold reached",
                               kLogSource,
                               {{"misses",
                                 std::to_string(heartbeat_misses_)}});
            }
          });
          on_transport_disconnected();
        }
      }
      return;
    }
    if (state_ == channel_state::reconnecting) {
      if (now >= next_retry_time_) {
        if (reconnect_budget_exhausted()) {
          detail::log_best_effort_noexcept([this] {
            if (logger_ != nullptr) {
              logger_->error("ipc: reconnect exhausted", kLogSource,
                             {{"attempts",
                               std::to_string(reconnect_attempts_)},
                              {"consecutive_failures",
                               std::to_string(consecutive_failures_)}});
            }
          });
          state_ = channel_state::closed;
          drop_outbound("reconnect-exhausted");
          return;
        }
        // Backoff elapsed: the transport may attempt a reconnect.
        reconnect_due_ = true;
      }
    }
  } catch (...) {
    detail::log_best_effort_noexcept([this] {
      if (logger_ != nullptr) {
        logger_->error("ipc: tick failed", kLogSource);
      }
    });
  }
}

void channel::close() noexcept {
  try {
    if (state_ == channel_state::closed) {
      return;
    }
    state_ = channel_state::closed;
    fail_pending(ipc_error(errors::kIpcNotConnected, "channel closed"));
    drop_outbound("closed");
    wipe_session_token(session_token_);
  } catch (...) {
    detail::log_best_effort_noexcept([this] {
      if (logger_ != nullptr) {
        logger_->error("ipc: close failed", kLogSource);
      }
    });
  }
}

std::chrono::milliseconds channel::reconnect_delay_for_attempt(
    std::uint32_t attempt) const noexcept {
  // base * 2^attempt, capped at max delay. Saturating: the doubling
  // stops at max_delay instead of overflowing for large attempts.
  std::chrono::milliseconds delay = options_.timeouts.reconnect_base_delay;
  const std::chrono::milliseconds max_delay =
      options_.timeouts.reconnect_max_delay;
  for (std::uint32_t i = 0; i < attempt; ++i) {
    if (delay >= max_delay) {
      return max_delay;
    }
    // Double without overflow: if delay > max/2, the next double would
    // exceed the cap, so return the cap directly.
    if (delay > max_delay / 2) {
      return max_delay;
    }
    delay *= 2;
  }
  return delay;
}

qcore::result<void> channel::queue_frame(const envelope& message) {
  auto encoded = encode_frame(message, options_.limits);
  if (!encoded.has_value()) {
    return qcore::result<void>::err(encoded.error());
  }
  // encoded is a non-const local result: take_value() after move is
  // the guardrails-approved pattern (never const before take_value).
  std::vector<std::uint8_t> bytes = std::move(encoded).take_value();
  if (outbound_.size() + bytes.size() > options_.limits.max_outbound_bytes) {
    if (message.kind == message_kind::handshake) {
      // D-46: the serialized handshake carries the token; wipe the
      // local copy on the rejection path too.
      qcore::security::secure_zero(bytes.data(), bytes.size());
    }
    return qcore::result<void>::err(
        ipc_error(errors::kIpcOutboundFull, "outbound queue is full"));
  }
  log_frame("out", message, "queued");
  outbound_.insert(outbound_.end(), bytes.begin(), bytes.end());
  if (message.kind == message_kind::handshake) {
    // D-46: the token now lives only in outbound_ (until
    // take_outbound hands it to the transport); wipe the local
    // serialized copy instead of letting it die unzeroed.
    qcore::security::secure_zero(bytes.data(), bytes.size());
  }
  return qcore::result<void>::ok();
}

void channel::fail_pending(const qcore::error& error) noexcept {
  // Full audit (run #39): this is the ONLY uncontained throwing path
  // in all of qcore-ipc — every other noexcept function either calls
  // only provably non-throwing operations (transparent find, byte
  // loop, arithmetic, clear/size/empty, noexcept virtuals) or wraps
  // its whole body in try/catch (tick, close,
  // on_transport_disconnected, on_reconnect_failed) or in
  // log_best_effort_noexcept (log_frame, invoke_response's callback).
  // The one throwing call here is the error COPY:
  // result<envelope>::err(error) takes the error by value, and
  // qcore::error owns two std::string members, so the copy can
  // allocate and throw (run #39: bad_array_new_length, channel.cpp
  // line 539). The two earlier paths in this function are gone for
  // good: vector::reserve (run #37) and the map move-out (run #38,
  // replaced by extract() below, which is noexcept by the standard).
  //
  // Decision — contain, don't remove noexcept and don't prevent the
  // copy: (a) removing noexcept would push the containment burden
  // onto the teardown path (~channel -> close -> fail_pending, which
  // must not throw) and every future caller; (b) preventing the copy
  // would mean a code-only error for EVERY drained response (losing
  // the message in the normal path) or changing the response_callback
  // contract (ripples through router/host/Step 2) — the copy is
  // inherent, N distinct results need N error objects; (c) containing
  // it keeps the normal path byte-identical and degrades only under
  // allocation failure. The per-iteration try is structural: ANY
  // throwing call added inside this loop later is contained too, so
  // the run #37/#38/#39 whack-a-mole ends here.
  //
  // The loop is bounded to the entries present on entry and holds no
  // iterator across the callback: a response callback may re-enter
  // and queue a new request (such entries stay pending, as with the
  // old move-out drain) or trigger a re-entrant close() that empties
  // the table (the empty() guard keeps extract() away from end(),
  // whose node would have no key to read). extract() stays OUTSIDE
  // the try: it is noexcept by the standard, and a failed extract
  // would leave an empty node whose key() is UB to read.
  const std::size_t count = pending_.size();
  for (std::size_t i = 0; i < count; ++i) {
    if (pending_.empty()) {
      break;
    }
    auto node = pending_.extract(pending_.begin());
    const std::uint64_t id = node.key();
    try {
      invoke_response(id, qcore::result<envelope>::err(error));
    } catch (...) {
      // Allocation failed while copying the error (OOM only): the
      // callback must still fire exactly once, so deliver a code-only
      // error — same code, empty message/category, built without
      // allocating (default-constructed error + int assignment +
      // moves only) — and log best-effort. The fallback construction
      // cannot throw: error's implicit default/move ctors only move
      // strings (noexcept), and result::err takes the moved error.
      qcore::error fallback;
      fallback.code = error.code;
      invoke_response(id,
                      qcore::result<envelope>::err(std::move(fallback)));
      detail::log_best_effort_noexcept([this, id] {
        if (logger_ != nullptr) {
          logger_->warning("ipc: fail_pending response failed", kLogSource,
                           {{"id", std::to_string(id)}});
        }
      });
    }
  }
}

void channel::account_dropped_outbound(std::size_t bytes,
                                       const char* why) noexcept {
  if (bytes == 0) {
    return;
  }
  dropped_outbound_bytes_ += bytes;
  detail::log_best_effort_noexcept([this, bytes, why] {
    if (logger_ != nullptr) {
      logger_->warning("ipc: dropped unsent outbound bytes", kLogSource,
                       {{"bytes", std::to_string(bytes)},
                        {"dropped_total",
                         std::to_string(dropped_outbound_bytes_)},
                        {"reason", why}});
    }
  });
}

void channel::drop_outbound(const char* why) noexcept {
  account_dropped_outbound(outbound_.size(), why);
  if (!outbound_.empty()) {
    qcore::security::secure_zero(outbound_.data(), outbound_.size());
  }
  outbound_.clear();
}

void channel::enter_reconnecting() noexcept {
  // The reconnect budget is NOT reset here: it survives across
  // reconnect cycles until a connection proves stable (see
  // on_transport_disconnected). Resetting it here would let a
  // flapping peer — connect, handshake, disconnect, repeat — retry
  // forever.
  state_ = channel_state::reconnecting;
  handshake_sent_ = false;
  handshake_received_ = false;
  handshake_complete_ = false;
  reconnect_due_ = false;
  // Drop queued outbound bytes: they belong to the dead session and
  // must never leak into the next one (a stale heartbeat sent after a
  // reconnect would arrive before the new handshake and kill the
  // channel). IPC-11: the drop is counted and logged.
  drop_outbound("reconnecting");
  next_retry_time_ =
      clock_->now() + reconnect_delay_for_attempt(reconnect_attempts_);
  detail::log_best_effort_noexcept([this] {
    if (logger_ != nullptr) {
      logger_->warning("ipc: entering reconnecting state", kLogSource);
    }
  });
}

void channel::invoke_response(std::uint64_t id,
                              qcore::result<envelope> outcome) noexcept {
  try {
    on_response_(id, std::move(outcome));
  } catch (...) {
    detail::log_best_effort_noexcept([this, id] {
      if (logger_ != nullptr) {
        logger_->warning("ipc: response callback threw", kLogSource,
                         {{"id", std::to_string(id)}});
      }
    });
  }
}

void channel::log_frame(std::string_view direction, const envelope& message,
                        std::string_view what) noexcept {
  // Kind + id + size only — never token bytes or payload contents.
  detail::log_best_effort_noexcept([this, direction, &message, what] {
    if (logger_ != nullptr) {
      std::string text = "ipc: ";
      text += kind_name(message.kind);
      text += " ";
      text += what;
      text += " (";
      text += direction;
      text += ")";
      logger_->debug(text, kLogSource,
                     {{"type", message.type},
                      {"id", std::to_string(message.correlation_id)},
                      {"size", std::to_string(message.payload.size())}});
    }
  });
}

qcore::result<void> channel::process_envelope(const envelope& message) {
  switch (message.kind) {
    case message_kind::handshake:
      return process_handshake(message);
    case message_kind::request:
    case message_kind::response:
    case message_kind::event:
    case message_kind::heartbeat:
      if (state_ != channel_state::connected) {
        return qcore::result<void>::err(ipc_error(
            errors::kIpcHandshakeRequired,
            "frame received before a successful handshake"));
      }
      if (message.kind == message_kind::request) {
        return process_request(message);
      }
      if (message.kind == message_kind::response) {
        return process_response(message);
      }
      if (message.kind == message_kind::event) {
        return process_event(message);
      }
      return process_heartbeat(message);
  }
  return qcore::result<void>::err(
      ipc_error(errors::kIpcBadEnvelope, "unknown message kind"));
}

qcore::result<void> channel::process_handshake(const envelope& message) {
  if (state_ == channel_state::connected) {
    return qcore::result<void>::err(ipc_error(
        errors::kIpcBadEnvelope, "unexpected handshake while connected"));
  }
  if (state_ != channel_state::connecting &&
      state_ != channel_state::handshaking) {
    return qcore::result<void>::err(ipc_error(
        errors::kIpcHandshakeRequired,
        "handshake received in an unexpected state"));
  }
  if (message.correlation_id != kReservedCorrelationId ||
      message.type != kHandshakeType ||
      message.payload.size() != kSessionTokenBytes) {
    return qcore::result<void>::err(
        ipc_error(errors::kIpcBadEnvelope, "malformed handshake frame"));
  }
  if (!session_token_.has_value()) {
    auto token = tokens_->next_token();
    if (!token.has_value()) {
      return qcore::result<void>::err(token.error());
    }
    session_token fetched = std::move(token).take_value();
    session_token_ = fetched;
    // D-46: same wipe contract as begin_handshake — the by-value
    // copy is wiped with secure_zero, the result storage is
    // overwritten best-effort.
    wipe_session_token(fetched);
    token = qcore::result<session_token>::ok(session_token{});
  }
  session_token received{};
  for (std::size_t i = 0; i < received.size(); ++i) {
    received[i] = message.payload[i];
  }
  const bool token_matches = tokens_equal(received, session_token_.value());
  // D-46: the received copy is dead after the comparison — wipe it
  // on both outcomes instead of letting it die unzeroed.
  wipe_session_token(received);
  if (!token_matches) {
    return qcore::result<void>::err(
        ipc_error(errors::kIpcInvalidToken, "handshake token mismatch"));
  }
  handshake_received_ = true;
  if (!handshake_sent_) {
    // The peer beat us to it: send our handshake now. The peer's side
    // is already in, so both flags hold after this — fall through to
    // complete the connection below (returning here would strand the
    // channel in handshaking forever: the peer sends no second
    // handshake).
    const auto started = begin_handshake();
    if (!started.has_value()) {
      return started;
    }
  }
  // Both sides sent AND received: the channel is connected.
  const auto now = clock_->now();
  state_ = channel_state::connected;
  handshake_complete_ = true;
  // The reconnect budget is NOT reset here: only a connection that
  // survives the stability period resets it (see
  // on_transport_disconnected). Record when this connection became
  // healthy instead.
  connected_since_ = now;
  handshake_deadline_.reset();
  reconnect_due_ = false;
  heartbeat_misses_ = 0;
  last_peer_activity_ = now;
  next_heartbeat_send_ = now + options_.timeouts.heartbeat_interval;
  next_miss_check_ = now + options_.timeouts.heartbeat_interval;
  detail::log_best_effort_noexcept([this] {
    if (logger_ != nullptr) {
      logger_->info("ipc: handshake complete", kLogSource);
    }
  });
  return qcore::result<void>::ok();
}

qcore::result<void> channel::process_request(const envelope& message) {
  if (message.correlation_id == kReservedCorrelationId) {
    return qcore::result<void>::err(ipc_error(
        errors::kIpcBadEnvelope, "request must carry a correlation id"));
  }
  // D-12: a response that cannot be queued — larger than
  // max_frame, or the outbound queue is full — must not close the
  // channel for every caller. It becomes an error response for
  // this request id (handler_failed / outbound_full); if even the
  // error response cannot be queued, it is dropped and logged.
  // Only framing or auth violations close the channel.
  const auto queue_or_error = [this, &message](const envelope& response) {
    auto queued = queue_frame(response);
    if (queued.has_value()) {
      return qcore::result<void>::ok();
    }
    const std::string_view code =
        queued.error().code == errors::kIpcOutboundFull
            ? kCodeOutboundFull
            : kCodeHandlerFailed;
    auto error_queued = queue_frame(make_error_response(message, code));
    if (!error_queued.has_value()) {
      detail::log_best_effort_noexcept([this, &message, &error_queued] {
        if (logger_ != nullptr) {
          logger_->warning(
              "ipc: error response dropped, outbound queue full",
              kLogSource,
              {{"type", message.type},
               {"error", error_queued.error().to_string()}});
        }
      });
    }
    return qcore::result<void>::ok();
  };
  if (!authorizer_->is_allowed(options_.peer_role, message.type)) {
    return queue_or_error(make_error_response(message, kCodeUnauthorized));
  }
  if (router_ == nullptr) {
    return queue_or_error(make_error_response(message, kCodeUnknownType));
  }
  auto response = router_->dispatch(message);
  if (!response.has_value()) {
    return queue_or_error(make_error_response(message, kCodeHandlerFailed));
  }
  return queue_or_error(response.value());
}

qcore::result<void> channel::process_response(const envelope& message) {
  if (message.correlation_id == kReservedCorrelationId) {
    return qcore::result<void>::err(ipc_error(
        errors::kIpcBadEnvelope, "response must carry a correlation id"));
  }
  const auto found = pending_.find(message.correlation_id);
  if (found == pending_.end()) {
    // A late response (after a timeout) or a stray id: drop it with a
    // warning and keep the channel up.
    detail::log_best_effort_noexcept([this, &message] {
      if (logger_ != nullptr) {
        logger_->warning("ipc: response for an unknown correlation id",
                         kLogSource,
                         {{"id",
                           std::to_string(message.correlation_id)}});
      }
    });
    return qcore::result<void>::ok();
  }
  // IPC-09: the reply type must match the request type recorded at
  // send time. A mismatch means the peer answered a different call
  // than the one this id belongs to: fail the pending request
  // (never deliver the foreign reply as its result) and log.
  const std::string expected_type = found->second.request_type;
  pending_.erase(found);
  if (message.type != expected_type) {
    detail::log_best_effort_noexcept([this, &message, &expected_type] {
      if (logger_ != nullptr) {
        logger_->warning("ipc: response type mismatch", kLogSource,
                         {{"id", std::to_string(message.correlation_id)},
                          {"expected_type", expected_type},
                          {"actual_type", message.type}});
      }
    });
    invoke_response(message.correlation_id,
                    qcore::result<envelope>::err(ipc_error(
                        errors::kIpcBadEnvelope,
                        "response type does not match request type")));
    return qcore::result<void>::ok();
  }
  if ((message.flags & kFlagError) != 0) {
    // IPC-10: the peer's error text is untrusted input — sanitize
    // control characters and truncate before it reaches logs or
    // callers; the mapped code is preserved and logged as-is.
    const std::string raw_code(message.payload.begin(),
                               message.payload.end());
    const int mapped_code = code_for_string(raw_code);
    std::string sanitized;
    sanitized.reserve(std::min<std::size_t>(raw_code.size(), 128U));
    for (const char ch : raw_code) {
      if (sanitized.size() >= 128U) {
        break;
      }
      const auto uc = static_cast<unsigned char>(ch);
      sanitized.push_back((uc < 0x20U || uc == 0x7FU) ? '?' : ch);
    }
    detail::log_best_effort_noexcept([this, &message, mapped_code,
                                      &sanitized] {
      if (logger_ != nullptr) {
        // The peer's own words, already sanitized and truncated above: a code
        // alone says a handler failed, never why. Run 49265734126 lost a whole
        // round to "peer_code=1008" with the reason available and unsaid.
        logger_->warning("ipc: peer returned an error", kLogSource,
                         {{"id", std::to_string(message.correlation_id)},
                          {"peer_code", std::to_string(mapped_code)},
                          {"peer_message", sanitized}});
      }
    });
    invoke_response(message.correlation_id,
                    qcore::result<envelope>::err(
                        ipc_error(mapped_code, sanitized)));
    return qcore::result<void>::ok();
  }
  invoke_response(message.correlation_id,
                  qcore::result<envelope>::ok(message));
  return qcore::result<void>::ok();
}

qcore::result<void> channel::process_event(const envelope& message) {
  if (message.correlation_id != kReservedCorrelationId) {
    return qcore::result<void>::err(ipc_error(
        errors::kIpcBadEnvelope, "event must carry correlation id 0"));
  }
  // IPC-01: events are authorized before delivery, exactly like
  // requests. An unauthorized event is dropped and logged (type only,
  // never the payload); the channel stays up — events have no
  // response frame to carry an error back, and one bad event must not
  // tear down an otherwise healthy session.
  if (!authorizer_->is_event_allowed(options_.peer_role, message.type)) {
    detail::log_best_effort_noexcept([this, &message] {
      if (logger_ != nullptr) {
        logger_->warning("ipc: unauthorized event rejected", kLogSource,
                         {{"type", message.type}});
      }
    });
    return qcore::result<void>::ok();
  }
  if (router_ == nullptr) {
    return qcore::result<void>::ok();
  }
  return router_->deliver_event(message);
}

qcore::result<void> channel::process_heartbeat(const envelope& message) {
  if (message.correlation_id != kReservedCorrelationId ||
      message.type != kHeartbeatType || !message.payload.empty()) {
    return qcore::result<void>::err(
        ipc_error(errors::kIpcBadEnvelope, "malformed heartbeat frame"));
  }
  return qcore::result<void>::ok();
}

}  // namespace qcore::ipc
