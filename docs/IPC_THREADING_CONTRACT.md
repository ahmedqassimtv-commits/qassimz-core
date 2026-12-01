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
- **Transport**: `connect` / `pump` / `send` / `close` and
  destruction run on the pump thread. The transport drives a
  non-owning `channel*`, so destruction order is fixed: destroy
  the transport BEFORE the channel.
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
