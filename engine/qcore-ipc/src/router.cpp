// qcore::ipc router implementation (Phase 4, Step 1: pure logic).
#include "qcore/ipc/router.hpp"

#include <utility>

#include "detail/ipc_log.hpp"
#include "qcore/error.hpp"

namespace qcore::ipc {
namespace {

qcore::error ipc_error(int code, const std::string& message) {
  return qcore::make_error(code, message, "qcore.ipc");
}

// Builds the error-code payload: the code string as UTF-8 bytes.
std::vector<std::uint8_t> code_payload(std::string_view code) {
  return std::vector<std::uint8_t>(code.begin(), code.end());
}

// D-34/F-06: every router log call goes through
// detail::log_best_effort_noexcept (the module's one guard) — a
// throwing logger must never propagate through dispatch into the
// pump.

}  // namespace

router::router(qcore::logging::logger* logger) : logger_(logger) {}

qcore::result<void> router::register_handler(const std::string& type,
                                             handler fn) {
  return register_handler(type, std::move(fn), payload_validator{});
}

qcore::result<void> router::register_handler(const std::string& type,
                                             handler fn,
                                             payload_validator validator) {
  // IPC-13: registration is a setup-time act. A handler that tries
  // to register (reentrantly, from inside dispatch) is rejected
  // instead of mutating the table mid-dispatch.
  if (dispatch_depth_ > 0) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument,
        "handler registration during dispatch is not allowed"));
  }
  if (type.empty() || type.size() > kMaxTypeLength) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument, "type must be 1..128 bytes"));
  }
  if (!fn) {
    return qcore::result<void>::err(
        ipc_error(qcore::errors::kInvalidArgument, "handler is empty"));
  }
  if (handlers_.find(type) != handlers_.end()) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument, "handler already registered"));
  }
  handlers_.emplace(type, std::move(fn));
  if (validator) {
    validators_.emplace(type, std::move(validator));
  }
  return qcore::result<void>::ok();
}

qcore::result<envelope> router::dispatch(const envelope& request) {
  if (request.kind != message_kind::request) {
    return qcore::result<envelope>::err(ipc_error(
        qcore::errors::kInvalidArgument, "dispatch needs a request"));
  }
  const auto found = handlers_.find(request.type);
  if (found == handlers_.end()) {
    detail::log_best_effort_noexcept([this, &request] {
      if (logger_ == nullptr) {
        return;
      }
      logger_->debug("ipc: unknown request type", "qcore.ipc",
                    {{"type", request.type},
                     {"id", std::to_string(request.correlation_id)},
                     {"size", std::to_string(request.payload.size())}});
    });
    return qcore::result<envelope>::ok(
        error_response(request, kCodeUnknownType));
  }
  // IPC-13: registration during dispatch (validator or handler, including
  // nested re-entrant dispatch) is rejected — keep depth incremented across
  // the entire dispatch scope via RAII.
  struct depth_guard {
    std::size_t& depth;
    explicit depth_guard(std::size_t& d) noexcept : depth(d) { ++depth; }
    ~depth_guard() noexcept { --depth; }
    depth_guard(const depth_guard&) = delete;
    depth_guard& operator=(const depth_guard&) = delete;
    depth_guard(depth_guard&&) = delete;
    depth_guard& operator=(depth_guard&&) = delete;
  } guard(dispatch_depth_);

  const auto validator = validators_.find(request.type);
  if (validator != validators_.end()) {
    bool valid = false;
    try {
      valid = validator->second(request.payload);
    } catch (...) {
      // A throwing validator cannot validate the payload: treat the
      // payload as invalid (bad_payload), never let it escape.
      // IPC-13: log it — a throwing validator is a defect in the
      // registrant's code, not a silent bad_payload.
      detail::log_best_effort_noexcept([this, &request] {
        if (logger_ == nullptr) {
          return;
        }
        logger_->warning("ipc: payload validator threw", "qcore.ipc",
                         {{"type", request.type},
                          {"id", std::to_string(request.correlation_id)}});
      });
      valid = false;
    }
    if (!valid) {
      return qcore::result<envelope>::ok(
          error_response(request, kCodeBadPayload));
    }
  }
  // Start with a handler-failed outcome: if the handler throws, the
  // outcome stays failed (a throwing handler is a handler failure,
  // never an escape). result<T> has no default constructor, so the
  // initial value must be an explicit err.
  qcore::result<std::vector<std::uint8_t>> outcome =
      qcore::result<std::vector<std::uint8_t>>::err(
          ipc_error(errors::kIpcHandlerFailed, "handler threw"));
  try {
    outcome = found->second(request.payload);
  } catch (const std::exception&) {
    // A throwing handler is a handler failure, never an escape.
    // IPC-13: log the throw distinctly (type/id/size only — the
    // exception text is handler-authored and may embed payload
    // data, so it is never logged).
    detail::log_best_effort_noexcept([this, &request] {
      if (logger_ == nullptr) {
        return;
      }
      logger_->warning("ipc: handler threw std::exception", "qcore.ipc",
                       {{"type", request.type},
                        {"id", std::to_string(request.correlation_id)},
                        {"size", std::to_string(request.payload.size())}});
    });
    outcome = qcore::result<std::vector<std::uint8_t>>::err(
        ipc_error(errors::kIpcHandlerFailed, "handler threw"));
  } catch (...) {
    detail::log_best_effort_noexcept([this, &request] {
      if (logger_ == nullptr) {
        return;
      }
      logger_->warning("ipc: handler threw unknown exception", "qcore.ipc",
                       {{"type", request.type},
                        {"id", std::to_string(request.correlation_id)},
                        {"size", std::to_string(request.payload.size())}});
    });
    outcome = qcore::result<std::vector<std::uint8_t>>::err(
        ipc_error(errors::kIpcHandlerFailed, "handler threw"));
  }
  if (!outcome.has_value()) {
    detail::log_best_effort_noexcept([this, &request] {
      if (logger_ == nullptr) {
        return;
      }
      logger_->debug("ipc: handler failed", "qcore.ipc",
                    {{"type", request.type},
                     {"id", std::to_string(request.correlation_id)},
                     {"size", std::to_string(request.payload.size())}});
    });
    return qcore::result<envelope>::ok(
        error_response(request, kCodeHandlerFailed));
  }
  envelope response;
  response.kind = message_kind::response;
  response.flags = kFlagAck;
  response.correlation_id = request.correlation_id;
  response.type = request.type;
  response.payload = std::move(outcome).take_value();
  return qcore::result<envelope>::ok(std::move(response));
}

qcore::result<envelope> router::make_event(
    const std::string& type, std::vector<std::uint8_t> payload) {
  if (type.empty() || type.size() > kMaxTypeLength) {
    return qcore::result<envelope>::err(ipc_error(
        qcore::errors::kInvalidArgument, "type must be 1..128 bytes"));
  }
  envelope event;
  event.kind = message_kind::event;
  event.flags = 0;
  event.correlation_id = kReservedCorrelationId;
  event.type = type;
  event.payload = std::move(payload);
  return qcore::result<envelope>::ok(std::move(event));
}

qcore::result<void> router::subscribe(std::string type,
                                      event_callback callback) {
  if (type.empty() || type.size() > kMaxTypeLength) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument, "type must be 1..128 bytes"));
  }
  if (!callback) {
    return qcore::result<void>::err(
        ipc_error(qcore::errors::kInvalidArgument, "callback is empty"));
  }
  subscribers_[std::move(type)].push_back(std::move(callback));
  return qcore::result<void>::ok();
}

qcore::result<void> router::deliver_event(const envelope& event) {
  if (event.kind != message_kind::event) {
    return qcore::result<void>::err(
        ipc_error(qcore::errors::kInvalidArgument,
                  "deliver_event needs an event envelope"));
  }
  const auto found = subscribers_.find(event.type);
  if (found == subscribers_.end()) {
    // No subscribers: drop silently (events are best-effort).
    return qcore::result<void>::ok();
  }
  // Snapshot the subscriber list before invoking: a callback may
  // subscribe a new callback (or, once an unsubscribe API exists,
  // remove one) — iterating the live vector would dangle on
  // reallocation. Every snapshot subscriber is invoked exactly once
  // for this event; subscribers added mid-delivery only see the NEXT
  // event.
  const std::vector<event_callback> snapshot = found->second;
  for (const auto& callback : snapshot) {
    try {
      callback(event);
    } catch (...) {
      // A throwing subscriber must not break the other subscribers or
      // escape into the channel: log best-effort and continue.
      detail::log_best_effort_noexcept([this, &event] {
        if (logger_ == nullptr) {
          return;
        }
        logger_->warning("ipc: event subscriber threw", "qcore.ipc",
                         {{"type", event.type}});
      });
    }
  }
  return qcore::result<void>::ok();
}

bool router::has_handler(std::string_view type) const noexcept {
  // Transparent lookup: no std::string construction, no allocation.
  return handlers_.find(type) != handlers_.end();
}

envelope router::error_response(const envelope& request,
                               std::string_view code) const {
  envelope response;
  response.kind = message_kind::response;
  response.flags = kFlagError;
  response.correlation_id = request.correlation_id;
  response.type = request.type;
  response.payload = code_payload(code);
  return response;
}

}  // namespace qcore::ipc
