// qcore::ipc router — pure request/response dispatcher + event fan-out
// (Phase 4, Step 1: pure logic, no transport).
//
// Mirrors the bridge's 3-argument register_handler pattern: a handler
// may declare a payload validator that runs BEFORE the handler; a false
// validator produces "bad_payload" and the handler never runs. A handler
// registered WITHOUT a validator has no payload check (its payload
// reaches the handler unchecked).
//
// Error responses carry the code string as payload ("unknown_type" /
// "bad_payload" / "handler_failed" — the same strings as the bridge
// where they apply) with the error flag set; success responses carry
// the handler's result bytes with the ack flag set. Both echo the
// request correlation id and type.
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/ipc/protocol.hpp"
#include "qcore/logging.hpp"
#include "qcore/result.hpp"

namespace qcore::ipc {

// Threading contract (precondition): the router is PUMP-THREAD
// CONFINED, like the channel and the transport. register_handler,
// subscribe, dispatch, make_event, deliver_event and has_handler run
// on the pump thread only; none of them is safe to call concurrently
// from another thread.
//
// - Registration is a setup-time act: before the channel starts, or
//   on the pump thread between pump rounds — never concurrently with
//   dispatch or delivery.
// - Handlers and validators run inline on the pump thread inside
//   dispatch. A handler returns bytes; it must not call channel or
//   transport APIs (reentrancy beyond the return value is not
//   supported).
// - Event delivery uses snapshot semantics: the subscriber list is
//   copied before invoking, so a callback that subscribes during
//   delivery does not affect the in-flight event (it sees the NEXT
//   event), and every snapshot subscriber is invoked exactly once.
//
// The pure layer carries no runtime thread-affinity checks by
// design; the contract is enforced by this documentation plus the
// snapshot test (SubscribeDuringDeliverySeesNextEventOnly).
// Cross-thread registration, if a future phase needs it, is a new
// design — not a silent extension of this contract. Full text:
// docs/IPC_THREADING_CONTRACT.md.
class router {
 public:
  // A request handler: payload bytes in, result bytes (or an error) out.
  using handler = std::function<qcore::result<std::vector<std::uint8_t>>(
      const std::vector<std::uint8_t>& payload)>;
  // A per-type payload validator: true when the payload is valid for
  // its type. Runs BEFORE the handler.
  using payload_validator =
      std::function<bool(const std::vector<std::uint8_t>& payload)>;
  using event_callback = std::function<void(const envelope& event)>;

  // `logger` is non-owning and may be null (no logging then). Logs
  // carry type + id + size only — never payload contents.
  explicit router(qcore::logging::logger* logger = nullptr);

  // Registers an exact-match handler type. Duplicate registration, an
  // empty or over-long type (>128 bytes), or an empty handler returns
  // err() (kInvalidArgument). No payload check: use the 3-argument
  // overload to add one. The type is taken by const reference: it is
  // copied once into the map, never moved-from (run #37 fix —
  // performance-unnecessary-value-param).
  qcore::result<void> register_handler(const std::string& type,
                                       handler fn);

  // Same as above, plus a payload validator for the type. An empty
  // validator behaves exactly like the 2-argument overload (no check).
  qcore::result<void> register_handler(const std::string& type,
                                       handler fn,
                                       payload_validator validator);

  // Dispatches one incoming request envelope and builds the response
  // envelope (kind=response, id and type echoed, flags ack or error).
  // The input must be a request envelope; anything else returns err()
  // (kInvalidArgument). Unknown types, failed validators and failed
  // handlers all return ok() holding an ERROR response envelope — the
  // failure is reported to the peer, not to the caller.
  qcore::result<envelope> dispatch(const envelope& request);

  // Builds a one-way event envelope (kind=event, id 0). Type must be
  // 1..128 bytes.
  qcore::result<envelope> make_event(const std::string& type,
                                     std::vector<std::uint8_t> payload);

  // Subscribes a callback to an event type. Multiple subscribers per
  // type are all invoked, in subscription order.
  qcore::result<void> subscribe(std::string type, event_callback callback);

  // Delivers an incoming event envelope to its subscribers. Unknown
  // types (no subscribers) are dropped silently (ok). Non-event
  // envelopes return err() (kInvalidArgument). A throwing subscriber
  // cannot escape: its exception is caught and logged best-effort.
  // The subscriber list is snapshotted before invoking: a callback
  // that subscribes during delivery does not affect the in-flight
  // event (the new subscriber only sees the next one), and every
  // snapshot subscriber is invoked exactly once.
  qcore::result<void> deliver_event(const envelope& event);

  bool has_handler(std::string_view type) const noexcept;

 private:
  envelope error_response(const envelope& request,
                          std::string_view code) const;

  qcore::logging::logger* logger_;
  // Transparent comparator (std::less<>): lookups accept
  // std::string_view with NO allocation — a noexcept lookup must never
  // construct a std::string (run #37 fix — bugprone-exception-escape
  // in has_handler, MSVC STL allocates on std::string construction).
  std::map<std::string, handler, std::less<>> handlers_;
  std::size_t dispatch_depth_ = 0;  // IPC-13: re-entrant registration guard
  std::map<std::string, payload_validator, std::less<>> validators_;
  std::map<std::string, std::vector<event_callback>, std::less<>>
      subscribers_;
};

}  // namespace qcore::ipc
