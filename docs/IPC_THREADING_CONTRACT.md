# IPC threading contract

Status: locked contract for `qcore-ipc` (channel, transport,
router). This document is the permanent home of the contract; the
headers carry the operative precondition text and point here
(`router.hpp`, `channel.hpp`). Changes to this contract are design
changes, not implementation details.

## The contract

**One thread — the pump thread — owns every IPC object.** The
channel, its transport, and the router are pump-thread confined:
every call into them, and their destruction, happens on the pump
thread. No channel, transport, or router call is safe from any
other thread.

Concretely:

- **Channel**: `connect` / `begin_handshake` / `send_request` /
  `send_event` / `take_outbound` / `on_bytes_received` / `tick` /
  `on_transport_connected` / `on_transport_disconnected` /
  `on_reconnect_failed` / `cancel_request` / `close` and
  destruction run on the pump thread. The injected clock and token
  source are only ever touched from the pump thread.
- **Transport**: `connect` / `pump` / `close` and
  destruction run on the pump thread. (There is no transport
  `send()` API: outbound bytes flow from the channel's
  `take_outbound()` through the transport's pump.) The transport
  drives a non-owning `channel*`, so destruction order is fixed:
  destroy the transport BEFORE the channel.
- **Router**: `register_handler` / `subscribe` / `dispatch` /
  `make_event` / `deliver_event` / `has_handler` run on the pump
  thread.

## Registration and callbacks

- Registration (`register_handler`, `subscribe`) is a setup-time
  act: before the channel starts, or on the pump thread between
  pump rounds. It is never concurrent with dispatch or delivery.
- Handlers and validators run **inline on the pump thread** inside
  `dispatch` (validator first; a false validator produces
  `bad_payload` and the handler never runs). A handler returns
  bytes; it must not call channel or transport APIs. Reentrancy
  beyond the return value is not supported.
- Response callbacks and event subscribers also run on the pump
  thread. Code that needs another thread (UI, disk, network) must
  hand work across explicitly (queue + wakeup); it must not call
  back into the channel, transport, or router from that thread.

## Event delivery: snapshot semantics

`deliver_event` copies the subscriber list before invoking
anyone:

- A callback that subscribes during delivery does **not** affect
  the in-flight event; the new subscriber sees the **next** event.
- Every subscriber in the snapshot is invoked **exactly once**,
  in subscription order.
- A throwing subscriber cannot escape: its exception is caught
  and logged best-effort, and delivery continues.

Pinned by the test `SubscribeDuringDeliverySeesNextEventOnly`
(`engine/qcore-ipc/tests/test_ipc_router.cpp`).

## Event authorization (IPC-01)

Events are authorized **before delivery**, on the pump thread,
exactly like requests: `channel::process_event` consults
`authorizer::is_event_allowed(peer_role, type)` and only then hands
the event to `router::deliver_event`.

- The event allow-list is **separate** from the request allow-list.
  `default_authorizer` takes both: `worker_allowlist` (requests a
  worker peer may call) and `worker_event_allowlist` (events a
  worker peer may send). Both default to empty — a worker may call
  nothing and send no events until a type is listed. The host role
  may call and send every type.
- An unauthorized event is **dropped and logged** (warning with the
  event type only — payloads are never logged). The channel stays
  up: events carry no response frame to return an error on, and one
  unauthorized event must not tear down a healthy session.
- Authorizers that predate the split keep working: the base
  `is_event_allowed` delegates to `is_allowed`, so a custom
  authorizer with one policy governs both until it overrides.

Pinned by the tests `UnauthorizedEventRejected` and
`AuthorizedWorkerEventDelivered`
(`engine/qcore-ipc/tests/test_ipc_channel.cpp`) and the
`DefaultAuthorizer` event cases in `test_ipc_auth.cpp`.

## Enforcement

The pure layer carries **no runtime thread-affinity checks** by
design: it stays assert-free and Linux-testable. The contract is
enforced by this document, the precondition text in the headers,
and the tests that pin the observable semantics (snapshot
delivery, exactly-once invocation).

## Extending the contract

Cross-thread registration or cross-thread calls, if a future
phase needs them, are a **new design** (mailboxes, wakeups,
ownership rules) — not a silent extension of this contract. Any
such change updates this document and the header preconditions in
the same PR.


## Breaking changes

### IPC-05 (defect sweep Commit 7): deterministic token is test-only

`qcore::ipc::deterministic_token_source` and its `default_token()`
(the fixed byte sequence 0x00..0x1F) are now compiled only under
`QASSIMZ_TESTING`. Production builds no longer expose a fixed,
publicly known session token. Production code must use
`cng_token_source` (BCryptGenRandom). Test targets are unaffected:
`qassimz_configure_test_target` defines `QASSIMZ_TESTING`.

## Behavior checklist (verified against code, DOC-03)

- Handshake deadline: `timeout_policy.handshake_timeout`
  (5000 ms default); expiry fails pending requests with
  `kIpcTimeout` and closes the channel.
- Client connect: `WaitNamedPipe` `FILE_NOT_FOUND` retries with
  25→200 ms backoff inside the connect deadline.
- Session token rotates per connection (re-fetched on every
  reconnect); `deterministic_token_source` exists only under
  `QASSIMZ_TESTING` (see Breaking changes).
- Reply correlation: a response whose type does not match the
  request type fails that request with `kIpcBadEnvelope`; the
  channel stays up.
- Peer error text is sanitized (control characters replaced)
  and truncated to 128 chars before it reaches the caller; the
  original peer code is preserved in the log.
- Outbound bytes dropped on reconnect/close are counted
  (`dropped_outbound_bytes()`) and logged.
- Inbound rate limit: `channel_options.max_inbound_frames_per_second`
  (10000 default, 0 disables); excess frames are dropped and
  counted (`rate_limited_frames()`).
- Callbacks may re-enter the channel (close/send from inside a
  callback): pending callbacks fire exactly once.
- Router: handler exceptions are logged (never the exception
  text) and answered with `kIpcHandlerFailed`; registering a
  handler during dispatch is rejected.
- Framing: the decoder never buffers more than one maximum
  frame plus its length prefix; oversize and malformed frames
  latch the decoder until reset.
