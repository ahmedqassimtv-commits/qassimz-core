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
  connecting. `begin_handshake()` fetches the session token from
  the token source and queues the handshake frame. The token
  rotates per connection (IPC-12): disconnect wipes the stored
  token and the next handshake re-fetches a fresh one, matching
  `channel.cpp` and `docs/IPC_THREADING_CONTRACT.md`.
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

## 8. Step 2 (implemented)

Win32 Named Pipes + Job Objects transport + a demo worker, proving
these 7 fault scenarios (tests in
`engine/qcore-ipc/tests/test_ipc_transport_win32.cpp`, Windows-only,
real pipes on the runner — see the per-scenario notes):

### 8.1 Pure-layer additions (Step 2, Linux-compilable)

- **Bounded queues** (`ipc_options` / `channel_options`): `max_pending_requests`
  (default 64, hard cap 1024) and `max_outbound_bytes` (default 4 MiB,
  hard cap 16 MiB). A configured limit of 0 or above the hard cap is
  REJECTED at validation (`kInvalidArgument`), never silently clamped
  (Step 1 principle). At runtime a full pending table fails with
  `kIpcTooManyPending` (1016), a full outbound queue with
  `kIpcOutboundFull` (1017); neither registers anything.
- **`cancel_request(id)`**: removes the pending entry and delivers
  `err(kIpcCancelled)` (1015) to its response callback exactly once.
  Unknown id → `err(kNotFound)`. The error outcome is built BEFORE
  erasing, so a failed allocation leaves the request pending and the
  caller may retry. A late response for a cancelled id is dropped
  (unknown-id path) and the channel stays up.
- **Duplicate correlation_id**: the channel never holds two pending
  entries with the same id. `send_request` advances past still-pending
  ids (`next_free_id()`); a defensive pre-check returns `err(kInternal)`
  if the id were still occupied (unreachable — fail closed). Note: a
  duplicate is resolved by allocating the next free id, NOT by failing
  the request — the invariant (no two entries, same id) holds and the
  request succeeds.
- **Destructor drops pending silently (ASan fix, Step 2)**: destroying
  a channel with pending requests does NOT invoke the response
  callback — the callback may touch state its owner already destroyed
  (an endpoint that destroys its response map before the channel
  produced a heap-use-after-free under ASan). `close()` is the only
  path that delivers the failure notifications: call it explicitly
  before destroying the channel when they are needed. Proven by
  `ChannelClose.DestroyingChannelDropsPendingSilently` /
  `ExplicitCloseDeliversPendingFailures`.
- **Deterministic fuzz test** (`tests/test_ipc_framing_fuzz.cpp`, 2
  tests, fixed seed 20261130, `std::mt19937_64` raw engine output only
  — no `std::uniform_int_distribution`, whose algorithm is
  implementation-defined and would differ between libstdc++ and MSVC
  STL): 10,000 inputs alternating pure random bytes and mutated valid
  frames, fed in 1–3 random chunks; decoder errors are only in
  {bad_magic, unsupported_version, frame_too_large, bad_envelope};
  plus a split-feed determinism check (1,000 inputs, whole vs
  byte-by-byte, outcomes must match exactly).
- **Fix batch (Step 2, before the PR #4 merge)** — the items below
  close the gaps found in the Step 2 review; each has a test:
  - **Decoder reset on connect/disconnect** (`channel.cpp`):
    `decoder_.reset()` in `on_transport_connected()` and
    `on_transport_disconnected()` — stale partial bytes from the old
    stream can never pollute the new one. Proven by
    `ChannelReconnect.PartialFrameDoesNotCorruptReconnect` (3 stale
    bytes fed, disconnect, reconnect, echo works).
  - **Flapping protection** (`timeout_policy.reconnect_stability_period`,
    default 5000 ms): the reconnect counters are reset ONLY after a
    connection survived the stability period (measured from the
    completed handshake, using the injected clock). A fast disconnect
    (or a disconnect before the handshake) increments
    `consecutive_failures_`; the budget is exhausted when EITHER
    `reconnect_attempts_` or `consecutive_failures_` reaches
    `reconnect_max_attempts` (`reconnect_budget_exhausted()`). 5000 ms
    = five heartbeat intervals, beyond the 3 s heartbeat-miss window,
    so a connection that survived it proved liveness beyond a full
    miss-detection cycle. Proven by
    `ChannelReconnect.RapidFlapExhaustsBudget` (5 fast flaps close the
    channel) and `ChannelReconnect.StableConnectionResetsBudget`
    (6000 ms survival resets both counters, fresh budget after).
    Consequence: `ChannelReconnect.CrashLoopStop` now expects
    `consecutive_failures() == 6` (the triggering fast disconnect is
    failure 1, plus 5 failed attempts).
  - **Router snapshot** (`router::deliver_event`): the subscriber list
    is copied before invoking — a callback that subscribes mid-delivery
    cannot break the loop (reallocation) and the new subscriber only
    sees the NEXT event. Proven by
    `RouterEvent.SubscribeDuringDeliverySeesOnlyNextEvent`. There is no
    unsubscribe API, so the unsubscribe half has no test.
  - **`next_free_id` test seam** (`detail::next_free_id_from` in
    `channel.hpp`): the probe extracted into a pure helper, tested in
    isolation by `ChannelIds.NextFreeIdSkipsBusyId` (busy id skipped,
    wraparound UINT64_MAX → 1, start 0 → 1, exhaustion → 0).
    `send_request()` also fails closed on id 0 now. The §8.1 wording
    above ("resolved by allocating the next free id, NOT by failing
    the request") matches the implementation. The real-API proof is
    `ChannelIds.SendRequestSkipsBusyId` (second fix batch): with id 2
    pending, `send_request()` takes 3 and succeeds — driven through
    the test-only seam `channel::set_next_id_for_test()` (positions
    the counter; the public API is monotonic, so the branch is
    otherwise reachable only on u64 wraparound). Production behavior
    unchanged.
  - **Destructor contract, docs strengthened** (`channel.hpp`):
    `close()` MUST be called before destruction when the failure
    notifications are needed (was "if needed"). Audit of every
    channel destruction site (worker main, all tests): no site needed
    a `close()` added — the two `ChannelClose` tests already prove the
    contract, and no test destroys a channel with a notification that
    matters outstanding.
  - **`unique_handle` treats NULL as empty** (`resource.hpp`,
    FROZEN Phase 02 file — explicitly authorized): new
    `resource_is_empty<R>` customization point (default: equal to
    `resource_empty<R>::value()`), specialized for HANDLE (NULL or
    INVALID_HANDLE_VALUE); `unique_resource` ctor and `reset()` use it.
    Proven by `UniqueHandle.NullHandleOwnsNothing` (Windows-only).
    Plus `UniqueHandle.ResetToNullReleasesAndEmpties` (second fix
    batch): `reset(NULL)` on a real event handle releases it and
    empties; `reset(NULL)` on an already-empty handle is a no-op.
  - **Second fix batch — C2662 + Windows pre-push checklist**: run
    #43 failed on `const auto pipe_name` + `take_value()` in the
    worker `main.cpp` (same error class as run #32, already banned by
    §2 — the fix batch reintroduced it). Fix: `const` dropped from
    `pipe_name`. Lesson recorded as `CI_GUARDRAILS.md` §6 (mandatory
    5-point line-by-line checklist before any push touching Windows
    code: const/value categories, Win32 mutable-pointer signatures,
    explicit includes + windows.h first, /W4 narrowing, focused
    manual review). The batch also added the missing explicit
    standard includes (`<cstdint>`, `<string>`, `<memory>`,
    `<chrono>`, `<cstddef>`) to `main.cpp`, `process_win32.cpp` and
    `transport_win32.cpp` per §6.3.
  - **Threading contract, documented** (`channel.hpp`, `transport.hpp`):
    single pump thread owns ALL channel/transport calls; NO call is
    safe from any other thread (no thread-safety was added — the
    contract is documented, not implemented); destruction order is
    transport before channel.
  - **Ceiling audit** (end to end): every `outbound_` append goes
    through `queue_frame`'s cap check; every `pending_` insert goes
    through `send_request`'s cap check; the decoder buffer is bounded
    by the length prefix (oversize rejected on the prefix alone).
    The one unproven path — handshake + request bytes counted
    TOGETHER against the outbound cap — is now proven by
    `ChannelLimits.HandshakeAndRequestCountTogetherAgainstOutboundCap`
    (71 + 38 = 109: cap 100 rejects, cap 110 accepts). No ceiling
    path remains unproven.

### 8.2 Transport (`engine/qcore-ipc/include/qcore/ipc/transport.hpp`, `process.hpp`)

- **Public headers stay pure C++20** (no `<windows.h>`); Win32 lives
  in `src/transport_win32.cpp`, `src/process_win32.cpp` and
  `src/detail/win32_util.hpp` only.
- **Threading contract (fix batch)**: the transport and the channel
  are NOT thread-safe. ONE thread — the pump thread — owns every call
  into the transport and its channel (create/connect/pump/disconnect/
  close, the PID setters, destruction). NO transport or channel call
  is safe from any other thread. `pump()` drives `channel.tick()`
  every round (timeouts, heartbeats, reconnect backoff all run off
  the same loop). The transport does NOT own the channel — destroy the
  transport BEFORE the channel (declare the channel first).
- **Hardening, all implemented**: `FILE_FLAG_FIRST_PIPE_INSTANCE` +
  `PIPE_REJECT_REMOTE_CLIENTS`; pipe DACL = current-user SID only
  (`EXPLICIT_ACCESS` + `SetEntriesInAclW`); client identity via
  `GetNamedPipeClientProcessId` matched against the launched worker's
  PID (server-side `expected_peer_pid`) and server identity via
  `GetNamedPipeServerProcessId` (client-side `expected_host_pid`);
  session token via the per-process env var `QASSIMZ_IPC_TOKEN`
  (64 hex chars) — NEVER the command line (pipe name on argv is not a
  secret). On a PID mismatch the server rejects with
  `kIpcPeerMismatch` and the pipe keeps listening (same instance,
  `DisconnectNamedPipe`, re-usable for the next client).
- **PID check is mandatory at connect() (fix batch)**: `connect()`
  rejects a missing PID with `kInvalidArgument` before touching the
  pipe — server side requires `expected_peer_pid`, client side
  requires `expected_host_pid`. `kInvalidArgument` (not a transport
  error) because no peer was contacted: the configuration itself is
  invalid. `set_expected_peer_pid()` / `set_expected_host_pid()` bind
  (or re-bind, e.g. a relaunched worker's new pid) the expected PID,
  effective on the NEXT `connect()`; there is no unset operation.
  Proven by `MissingPidRejected` (unset → `kInvalidArgument`; after
  the setter the connect proceeds to a timeout) and by
  `WorkerCrashAndRecover` (PID check stays on across the relaunch).
- **ConnectNamedPipe timeout reap (fix batch)**: on `WAIT_TIMEOUT`,
  `connect_server()` cancels THE SPECIFIC operation with
  `CancelIoEx(pipe, &ov)` and waits for the I/O to complete fully
  (event signaled + `GetOverlappedResult` to reap) BEFORE returning —
  the stack `OVERLAPPED` must never die while the operation is still
  pending (the old `CancelIo(); return err(kIpcTimeout);` could let
  the completion write into freed stack). Same reap on the
  `WAIT_FAILED` path (last-error captured first). Proven by
  `MissingPidRejected`'s server-side timeout half.
- **Win32 compile fixes (fix batch)**: `process_win32.cpp` now
  includes `qcore/ipc/protocol.hpp` (it used `kIpcTransportError` /
  `kIpcTimeout` without it — an MSVC-only compile error) and an
  explicit `<windows.h>`; the `CreateProcessW` environment block is a
  local mutable copy (`std::vector<wchar_t> env_block =
  std::move(env).take_value()`) — `result<T>::value()` has no
  non-const overload, so `env.value().data()` is `const wchar_t*`
  (C2664); never cast away. `transport_win32.cpp` has an explicit
  `<windows.h>` FIRST, before `Aclapi.h` / `bcrypt.h` (same ordering
  principle in every Win32 TU; audited: all other `errors::` names
  resolve, all other `.value().data()` uses feed const params or
  mutable locals).
- **Job Objects** (`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`): the child is
  created `CREATE_SUSPENDED`, assigned to the job, then resumed — so
  it can never run outside the job. If the assign fails, the child is
  terminated before it runs. Graceful shutdown (`demo.shutdown`) runs
  before any forced kill.
- **Production token source**: `cng_token_source` uses
  `BCryptGenRandom` (`BCRYPT_USE_SYSTEM_PREFERRED_RNG`), a fresh
  token per call; the channel caches the first one for the session.
- **Demo worker** (`apps/qassimz-ipc-worker`, console exe, Windows
  only): `wmain` (not `main`) — the pipe name arrives as UTF-16, so a
  non-Latin pipe name survives intact (converted with
  `detail::wide_to_utf8`); MSVC selects `wmainCRTStartup`
  automatically for a console app, no `/SUBSYSTEM` / `/ENTRY` change
  (none exists in `QassimzCompiler.cmake`). Connects as a pipe
  client, handles `demo.echo` (payload unchanged), `demo.delay`
  (sleeps 300 ms, then replies — lets the host prove a request
  timeout) and `demo.shutdown` (replies "bye", flushes, exits 0).
  `QASSIMZ_IPC_HOST_PID` is REQUIRED: the worker fails startup
  (exit 1) when it is missing, empty, or not a decimal pid — an unset
  PID would mean "accept any server". On a pipe break it does NOT
  exit — it retries through the channel's reconnect machine (bounded
  attempts + backoff + crash-loop stop). Exit codes: 0 clean shutdown,
  1 startup failure, 2 channel closed unexpectedly. The worker exe is
  built next to the test binary (shared `RUNTIME_OUTPUT_DIRECTORY`)
  and the tests locate it via `GetModuleFileNameW` — no `-D` path
  (backslash escape corruption). A global output dir was NOT used:
  `ci.yml` references the crash-test exe by its default path.

### 8.3 The 7 fault scenarios — evidence

| # | Scenario | Proof |
|---|----------|-------|
| 1 | Standalone worker handles a request | `EchoRoundTrip` (in-process pair over a real pipe) + `GracefulShutdownNoOrphans` / `WorkerCrashAndRecover` (real worker exe, echo works before the fault). |
| 2 | Worker crash → detect + recover | `WorkerCrashAndRecover`: real worker terminated (`TerminateProcess`); host enters `reconnecting`; relaunched worker (same pipe, same job) serves echo again — with the PID check STILL ON: the test re-binds the new worker's pid via `set_expected_peer_pid()` before reconnecting; clean shutdown after. |
| 3 | Connection / request timeout | `ConnectTimeout`: no server → `kIpcTimeout`. `RequestTimeoutOverPipe`: `demo.delay` (300 ms) vs 100 ms request timeout → callback `kIpcTimeout` exactly once, late response dropped, channel stays connected, later echo works. Pure part: `ChannelRequest.Timeout`. |
| 4 | Disconnect + reconnection | `DisconnectAndReconnect`: worker drops its handle → both channels `reconnecting` → re-rendezvous → echo works. Pure part: `ChannelReconnect.HappyPath` / `CrashLoopStop`. |
| 5 | Malformed / oversized message | `MalformedMessageClosesChannel` (bare client writes garbage → channel closed) and `OversizedMessageRejected` (length prefix 0xFFFFFFFF → closed on the prefix alone). Pure part: `FramingStrict.BadMagic`, `FramingLimits.OversizeFeedFailsOnPrefixAlone`. |
| 6 | Unauthorized request (invalid token / PID mismatch / missing PID) | `WrongTokenRejected`: mismatched tokens → BOTH channels close. `PidMismatchRejected`: server-side (wrong `expected_peer_pid` → `kIpcPeerMismatch`, pipe keeps listening — second client gets the same rejection) and client-side (wrong `expected_host_pid` → `kIpcPeerMismatch`). `MissingPidRejected`: connect() with an unset PID → `kInvalidArgument` (both sides, before touching the pipe); after the setter the connect proceeds to a timeout. Pure part: `ChannelHandshake.InvalidTokenClosesChannel`, `ChannelPid.ValidatePeerPid`. |
| 7 | Host closes → workers terminated cleanly, no orphans | `GracefulShutdownNoOrphans`: `demo.shutdown` → "bye" → worker exits 0, `is_running() == false`. `JobKillOnClose`: closing the Job Object kills the worker (`KILL_ON_JOB_CLOSE`) — `wait_for_exit` succeeds, no orphan. The job test SKIPs (not fails) when the runner forbids assigning a process to a job (nested-job restriction); the graceful test uses the same launch path and would fail on a real launch bug, so the skip cannot hide one. |

## 9. Open points

- RESOLVED (Step 2): the production `token_source` is
  `cng_token_source` (BCryptGenRandom) — see §8.2. The pure layer
  keeps only the interface + the deterministic test source.
- RESOLVED (Step 2 fix batch): the transport `expected_peer_pid` /
  `expected_host_pid` are NO LONGER fixed at creation —
  `set_expected_peer_pid()` / `set_expected_host_pid()` re-bind the
  expected PID, effective on the next `connect()`; there is no unset
  operation (the check is mandatory). The crash-recovery test now
  runs WITH the pid check across the relaunch
  (`WorkerCrashAndRecover`); the mandatory rule is proven by
  `MissingPidRejected`.
- Win32-only code cannot be proven locally: the Linux build never
  compiles `transport_win32.cpp`, `process_win32.cpp`, the worker, or
  the transport tests. CI (MSVC + clang-tidy 22.1.8) is the final
  judge for all Win32 code — the local dry review (include/type audit
  of every Win32 TU) is not a substitute.
- RESOLVED (owner decision 2026-12-01): **host integration is
  the start of Phase 05**, not a Phase 04 step.
  `engine/qcore-host` and `apps/qassimz-host` remain UNTOUCHED
  in Phase 04; wiring the transport + worker into the host
  (session management, worker supervision, restart policy)
  begins only after Phase 04 closes and the amendment waves in
  `docs/V0_2_1.md` complete.
- Error responses carry the code string as payload bytes; the channel
  maps the string back to a numeric code for the response callback.
  If a future version needs structured error payloads, the mapping
  table in `channel.cpp` (`code_for_string`) is the single place to
  extend. Step 2 added the `cancelled` / `too_many_pending` /
  `outbound_full` / `transport_error` strings there (codes 1015–1018).
- The `verify_crash.ps1` `-ExpectedVersion` derivation (run #35 fix)
  is unaffected: the IPC protocol version is independent of the app
  version by design.
- Local verification: `qc-verify-step4.sh` (ipc suite in all 3
  configs) + `qc-gate.sh` (all ipc TUs) + a full-tree Linux cmake
  build; CI (MSVC) is the final judge for Windows-only code in
  Step 2.

- Phase 04 status (2026-12-01): Step 1 (protocol + pure
  channel/router) merged via PR #3; Step 2 (Win32 transport,
  process/job layer, demo worker, 7 fault scenarios) merged
  via PR #4; CI speedup merged via PR #5; changed-files
  clang-tidy merged via PR #6 (`e5cc24a`, run #57 green — see
  `docs/CI_GUARDRAILS.md` §7). The docs closeout PR records
  the tidy lock and the v0.2.1 scope; the phase tag and formal
  close follow on the owner's word after that PR merges.
