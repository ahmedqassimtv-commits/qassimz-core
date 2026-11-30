# Phase 04 — IPC & Process Isolation: Design Plan

Status: **Step 1 IMPLEMENTED (pure logic, Linux-verified)**; Step 2
(Win32 transport) not started. Phase 03 closed on tag
`phase-03-complete` → 0c0c6d5; run #36 all 6 green, 288/288, zero
clang-tidy warnings, crash-test JSON version 0.2.0.

Scope (owner order, 2026-11-30): build the IPC layer for the CURRENT
application and its workers only. **No multi-app Guardian yet** — the
focus is isolation and stability of this app and its workers.

## 1. Frozen wire format (do not change without owner approval)

Frame: `u32 LE frame_len` (bytes after the length field) + envelope.

Envelope:

```text
magic "QIPC" (4B) | version u8 (=1) | kind u8 | flags u8 | reserved u8 (0)
| correlation_id u64 LE | type_len u16 LE | type UTF-8 (1..128 bytes)
| payload_len u32 LE | payload bytes (opaque)
```

- Protocol version is `kIpcProtocolVersion = 1`, an IPC-only constant —
  unrelated to the app version (0.2.0). A version bump of the app never
  changes the wire protocol unless this constant is bumped.
- Kinds: 1 = handshake, 2 = request, 3 = response, 4 = event,
  5 = heartbeat. Flags: bit0 = ack, bit1 = error; bits 2..7 reserved 0.
- Correlation id: u64, per-channel monotonic from 1; 0 is reserved for
  handshake / heartbeat / event. Responses echo the request id.
- Handshake frames carry type `"ipc.handshake"` and a 32-byte session
  token payload; heartbeat frames carry type `"ipc.heartbeat"` and an
  empty payload. Both carry correlation id 0.
- Limits: default max frame 1 MiB, configurable via `ipc_options`,
  hard cap 16 MiB (a larger configured limit is rejected, never
  silently clamped). Max type length 128 bytes.

## 2. Module map (Step 1, `engine/qcore-ipc`)

| File | Contents |
| --- | --- |
| `include/qcore/ipc/protocol.hpp` | Constants, `envelope`, `ipc_options` + validation, IPC error codes (1001–1014), error code strings |
| `include/qcore/ipc/framing.hpp` + `src/framing.cpp` | `encode_frame`, strict incremental `frame_decoder` |
| `include/qcore/ipc/auth.hpp` + `src/auth.cpp` | `session_token`, `token_source`, `deterministic_token_source`, constant-time `tokens_equal`, `role`, `authorizer` / `default_authorizer` |
| `include/qcore/ipc/router.hpp` + `src/router.cpp` | `router`: 3-arg `register_handler` (validator runs before the handler), `dispatch`, `make_event`, `subscribe` / `deliver_event` |
| `include/qcore/ipc/channel.hpp` + `src/channel.cpp` | `clock_source`, `timeout_policy`, `channel_state` FSM, `channel` |
| `src/detail/ipc_log.hpp` | Pure-platform `log_best_effort_noexcept` (mirrors the host helper; swallows — no debugger fallback on pure platforms) |
| `tests/test_ipc_*.cpp` | protocol / framing / channel / auth / router suites |

Public headers include only C++20 + qcore headers. No `<windows.h>`,
no platform headers anywhere in Step 1.

## 3. Channel FSM

States: `disconnected → connecting → handshaking → connected →
reconnecting → connecting … → closed` (terminal).

- `on_transport_connected()` moves disconnected/reconnecting to
  connecting. `begin_handshake()` generates the session token (cached
  for the session — a reconnect reuses it, because the worker was given
  that token out-of-band) and queues the handshake frame.
- Connected requires BOTH sides sent AND received a valid handshake.
  A peer that sends its handshake first is answered, not rejected:
  the channel sends its own handshake and completes immediately
  (returning to handshaking there would strand it — the peer sends no
  second handshake).
- Any request / response / event / heartbeat before a successful
  handshake is rejected (`kIpcHandshakeRequired`) and the channel
  closes (fail closed). The one exception: a response with an unknown
  correlation id (a late response after a timeout) is dropped with a
  warning and the channel stays up.
- A frame-level protocol violation (bad token, malformed handshake,
  handshake while connected) closes the channel. A structural decoder
  violation (bad magic, unsupported version, oversize, bad envelope)
  also closes it. The decoder decides oversize from the length prefix
  alone, so a malicious peer cannot force unbounded buffering.
- Entering `reconnecting` clears the outbound queue: queued bytes
  belong to the dead session and must never leak into the next one
  (a stale heartbeat arriving before the new handshake would kill the
  channel).

## 4. Timeouts, heartbeats, reconnection

Policy defaults (`timeout_policy`): request timeout 5000 ms; heartbeat
interval 1000 ms, miss threshold 3; reconnect max 5 attempts, base
delay 100 ms exponential ×2, max delay 5000 ms.

- Pending requests carry a deadline (`now + request_timeout`); `tick()`
  sweeps them and completes expired ones with `kIpcTimeout`.
- Heartbeats are sent when due; every valid frame received while
  connected resets the miss counter (any activity is liveness). One
  miss is counted per silent interval; at the threshold the channel
  enters `reconnecting` and pending requests fail with
  `kIpcNotConnected`.
- Reconnect backoff: `delay(attempt) = min(base * 2^attempt, max)`,
  saturating (safe for any attempt count). `tick()` in `reconnecting`
  sets `reconnect_due()` when the backoff elapsed; the transport then
  re-establishes the pipe and calls `on_transport_connected()`. Each
  failed transport attempt is reported via `on_reconnect_failed()`,
  which increments `reconnect_attempts_` and `consecutive_failures_`;
  at the attempt budget the channel closes (crash-loop stop) and logs
  the counts. A reconnect budget of 0 disables reconnect entirely
  (a disconnect closes the channel).
- Time comes from an injected `clock_source` (never wall-clock sleeps
  in pure code). `tick()` is the only time-driven entry point.

## 5. Auth & authorization

- Session token: 32 raw bytes in the handshake payload. Validation is
  constant-time (`tokens_equal`, no early exit). The token source must
  return the same token for the whole session; `deterministic_token_source`
  does (default bytes 0x00..0x1F). The production random source
  (BCryptGenRandom) lands in Step 2 — it is NOT in this pure layer.
- Authorization: `authorizer` maps a PEER role to the request types it
  may call. Host role = all types; worker role = allowlist only
  (`default_authorizer`, empty by default — fail closed). The check
  runs on the RECEIVING side, before dispatch; a denied request gets
  an error response with payload `"unauthorized"` (`kIpcUnauthorized`).
  Events are not authorized (subscribers decide); only requests are.
- PID binding is Step 2: the pure layer takes
  `std::optional<std::uint32_t> expected_peer_pid` in
  `channel_options` and exposes `validate_peer_pid()` for the transport
  to call with the PID it learned via `GetNamedPipeClientProcessId`.
  Unset in Step 1 (any PID accepted).

## 6. Router

- `register_handler(type, handler)` / `(type, handler, validator)`
  mirroring the bridge's 3-argument pattern. Duplicate registration,
  empty/over-long type, or an empty handler → `kInvalidArgument`.
- `dispatch(request)` returns ok() holding the response envelope in
  all cases the peer must hear about: unknown type → `"unknown_type"`,
  validator false → `"bad_payload"` (handler never runs), handler
  error or handler throw → `"handler_failed"`. All echo the request
  correlation id and type; success carries the ack flag, errors the
  error flag. A throwing validator is treated as a failed validation
  (`"bad_payload"`); no exception escapes `dispatch()`.
- `make_event` builds event envelopes (id 0); `subscribe` /
  `deliver_event` fan events out to subscribers in subscription order.
  Unknown event types are dropped silently; a throwing subscriber is
  caught, logged best-effort, and does not break the other
  subscribers.

## 7. Logging

- Logs carry kind + id + size ONLY — never token bytes or payload
  contents (same rule as the bridge). The channel and router take an
  optional non-owning `logger*` (null = no logging).
- `close()`, `tick()`, `on_transport_disconnected()`,
  `on_reconnect_failed()` are `noexcept`; user callbacks invoked from
  them are wrapped so no exception escapes. Logging inside noexcept
  paths goes through `detail::log_best_effort_noexcept`.

## 8. Step 2 preview (NOT started)

Win32 Named Pipes + Job Objects transport + a demo worker, proving
these 7 fault scenarios:

1. Standalone worker runs and handles a request.
2. Worker crash: detected and recovered from.
3. Connection / request timeout.
4. IPC disconnect & reconnection.
5. Malformed / oversized message.
6. Unauthorized request (invalid token or mismatched PID).
7. Host shutdown kills workers cleanly — no orphans.

Mandatory hardening (owner order):

- `FILE_FLAG_FIRST_PIPE_INSTANCE` + `PIPE_REJECT_REMOTE_CLIENTS`
  (no pipe squatting, no network clients).
- Pipe DACL restricted to the current user SID only.
- Client identity via `GetNamedPipeClientProcessId`, matched against
  the PID of the worker the host actually launched.
- Session token passed via `stdin` or a dedicated per-process
  environment variable — NEVER the command line (visible in Task
  Manager).
- `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`: all workers die automatically
  if the host dies, with a graceful-shutdown path before the forced
  kill.

## 9. Open points

- The production `token_source` (BCryptGenRandom) is Step 2 work; the
  pure layer only defines the interface and the deterministic test
  source.
- Error responses carry the code string as payload bytes; the channel
  maps the string back to a numeric code for the response callback.
  If a future version needs structured error payloads, the mapping
  table in `channel.cpp` (`code_for_string`) is the single place to
  extend.
- The `verify_crash.ps1` `-ExpectedVersion` derivation (run #35 fix)
  is unaffected: the IPC protocol version is independent of the app
  version by design.
- Local verification: `qc-verify-step4.sh` (ipc suite in all 3
  configs) + `qc-gate.sh` (all ipc TUs) + a full-tree Linux cmake
  build; CI (MSVC) is the final judge for Windows-only code in
  Step 2.
