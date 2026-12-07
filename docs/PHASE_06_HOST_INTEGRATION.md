# Phase 06 — HOST INTEGRATION

Status: **Steps 1-4 landed; all Step 4 items closed on hosted CI
except GAP-02 (real Defender lock, owner's PC). Exit gate below:
all hosted-CI criteria met; two owner-PC checks remain open and are
accepted (see "Exit gate" and `docs/ACCEPTED_OPEN_ITEMS.md`).**
Steps 2–3 went green on run #176 (9/9); the medium-fix batch
that followed closed on run #180 (9/9, head `e414d31`).

Phase 05 built and proved the libraries; nothing in the shipped app
used them. Phase 06 wires them into the running host, and makes
every startup failure visible to the user instead of silent. This
closes the two gaps recorded in
[`docs/PHASE_05_SECURITY_AND_STORAGE.md`](PHASE_05_SECURITY_AND_STORAGE.md)
§9: "Host does not use `qcore-storage` yet" and "Production code
does not yet use `qcore-storage` / signature / DPAPI / credential /
authenticode".

Out of scope for the whole phase: performance work (Phase 07), new
modules/renderers/graphics, an updater, UI or bridge-protocol
redesign, changes to Phase 01–05 public APIs, the self-hosted
runner, code-signing certificates. Approved exceptions to the
public-API line, approved by the owner in this batch: the two
`engine/qcore-ipc/include/qcore/ipc/transport.hpp` setters
(`set_expected_peer_pid`, `set_expected_host_pid`) now return
`qcore::result<void>` (D-11 rejects PID 0 fail-closed), the
`process.hpp` additions (`job_object_options`,
`active_process_count`, `native_handle`), and a comment-only
change in `signature.hpp`. Issues #33, #34, #35 (runtime
revocation pieces) stay open and unimplemented: all three depend on
an update flow that does not exist yet.

---

## Exit gate

Phase 06 is closed when every box below is checked or is listed as an
accepted open item. State as of `main` after PR #70 and PR #71.

- [x] **Storage live in the host.** `host::create` opens the storage
  stack first when `storage_root` is set; unrecoverable failures return
  the original storage error, recoverable ones run degraded with notes
  (Step 1; `engine/qcore-host/src/host.cpp`, `storage_runtime.cpp`).
- [x] **Worker supervised.** Job-object launch, per-launch session token,
  PID and SID identity checks, versioned handshake proven by
  `worker.ping`, bounded restart, ordered shutdown (Step 2).
- [x] **Worker binary verified before every launch.** Content-hash pin
  or Authenticode with a pinned thumbprint; signed manifest and
  persistent rollback guard when a manifest is present. Failure is
  terminal and visible (Step 3).
- [x] **Visible failure.** Startup storage failures show an error box;
  worker failure and post-startup storage errors reach the user through
  `on_degraded` and the `host.degradation` bridge event (Steps 1-3).
- [x] **Step 4 items 4.1 to 4.6 closed on hosted CI.** The standard-user
  suites (4.1, 4.2) run in the `windows-msvc-release` job through
  `.github/scripts/run_as_standard_user.ps1` with
  `-ExpectedPassed 3` in `.github/workflows/ci.yml`; the real
  `sleep_ms` tests (4.4) are in
  `engine/qcore-storage/tests/test_storage_sleep_timing.cpp`.
- [x] **No silent skips.** The GTEST_SKIP allow-list gate runs on every
  test job and is empty.
- [x] **Public API documented.** `docs/ENGINE_API.md`.
- [ ] **CI green on the closing commit.** Record the run number and head
  SHA here when closing: `run #____ at ________`. (Not verified when
  this section was written.)
- [ ] **Manual host run on the owner's PC** (`PHASE_03_FOUNDATION_AND_HOST.md`
  §9). Not done. Accepted open item.
- [ ] **GAP-02: real Defender lock.** Not covered. Accepted open item.

A tag is not part of the gate. `phase-06-complete` points at the Phase
06 merge (`16800c6`, 2026-12-05); hardening batches landed after it.
Any `v0.3.0` tag is the owner's decision.

### Accepted open items

Full list with reasons: [`ACCEPTED_OPEN_ITEMS.md`](ACCEPTED_OPEN_ITEMS.md).
In short: GAP-02, the Phase 03 §9 manual host run, and Issues #33, #34,
#35 (deferred to an updater phase). None can close on a hosted runner.

---

## Step 1 — storage bring-up in the host (done)

The host opens and owns its storage at startup
(`qcore::host::storage_runtime`), and any failure is visible and
honest.

### Open order (load-bearing)

1. `secure_data_directory(root)` — creates and DACLs the root
   before anything is written under it.
2. `instance_lock(root/instance.lock)` — single instance. Taken
   before any other storage file is touched, so a second instance
   can never race the first over the same state. The lock moved
   from `apps/qassimz-host` into the runtime (APP-05 ownership);
   the second-instance user experience is unchanged (explicit
   "already running" message, exit `kExitStartupFailure`).
3. `recovery_journal(root/recovery.journal)` — must exist before
   the migration it wraps.
4. `settings_store(root/settings.json)`.
5. `database(root/qassimz.db)` + migrations, wrapped in a journal
   `begin("db.migrate", "from=<v> to=<v>")` / `complete` pair.
6. `cache(root/cache)` — last, because it is the only component
   whose failure degrades instead of refusing startup.

Storage root: the app's data directory
(`%LOCALAPPDATA%\QASSIMZ.Host`) — the same root the crash dumps
and window state already use. One root, no scattered state. The
host opens storage **first** in `host::create`, before COM and the
window, so an unrecoverable failure exits before any UI exists.
An empty `host_options.storage_root` disables storage (explicit
opt-in for embedders/tests); the shipped app always sets it.

### Failure classification

Unrecoverable — `host::create` returns the original storage error
(code preserved, path appended to the message); `main` shows it in
a message box ("QASSIMZ Host could not open its storage." + the
message + the error code) and exits `kExitStartupFailure`. The
host never runs with half a storage stack:

- root securing failure
- instance lock failure (including `kStorageAlreadyRunning`,
  which keeps its dedicated "already running" message)
- journal open failure (other than the corrupt-quarantine retry)
- settings load failure (`kStorageSettingsInvalid`,
  `kStorageSchemaTooNew`, IO)
- database open failure; migration or backup failure (the
  migration rolls back transactionally and the previous schema +
  data stay intact)
- `record_start()` failure: a write failure on the authoritative
  database that just opened is treated as unrecoverable, not
  logged-and-continued

Degraded — the host runs, the affected feature is disabled or
recovered, and the state is visible (logged at startup and emitted
to the UI as the `host.storage_status` bridge event
`{enabled, degraded, notes}` once the host is running; also
readable via `host::storage_status()`):

- cache open failure → cache disabled (`cache() == nullptr`)
- settings recovered from backup
- recovery journal torn final line (truncated)
- recovery journal corrupt → quarantined, retried once; success
  degrades with history reset, a second failure refuses startup
- interrupted `db.migrate` journal record → completed after the
  transactional migration completed, with a recovery note
- any other pending journal op → named in a note, left pending
  for its owner (unknown ops are never completed)
- a runtime storage error after startup → returned to the caller,
  recorded in `state().last_runtime_error`, and appended to the
  visible notes; never thrown, never swallowed

### Start bookkeeping

Migration v1 creates `host_meta(key, value)`. `record_start()`
upserts `start_count` + 1, `last_start_utc` (ISO-8601 UTC), and
`clean_shutdown = 0` in one transaction; `run()`'s post-loop
cleanup records `clean_shutdown = 1` via `storage_->shutdown()`
(after the webview reset, before `CoUninitialize`; a failure is
logged and never blocks exit). `previous_shutdown_was_clean()`
distinguishes a crash from a clean exit on the next start (first
run counts as clean). `WM_ENDSESSION` deliberately does not record
a clean shutdown: session termination is not an app-clean exit,
and the next start honestly observes it. The teardown watchdog
steps and the shutdown latch are untouched.

### Tests

`engine/qcore-host/tests/test_storage_runtime.cpp` — every test
names the failure it catches: corrupt database fails closed and
writes nothing; unusable root fails with its path; lock held by
another holder; migration failure rolls back and refuses (data +
schema intact, interrupted-migration record recovered next open);
second instance never double-opens; cache failure degrades;
settings backup recovery degrades; pending-migration journal
recovery; corrupt-journal quarantine recovery; runtime errors
surface without crashing; clean-shutdown flag round-trips;
start bookkeeping; and (Windows) `host::create` with a corrupt
database fails with the storage error before any window exists.

### Judgment calls

- `secure_data_directory` is Windows-only (kUnsupported stub
  elsewhere). The POSIX branch of the runtime's root securing
  creates the directory with owner-only permissions so the
  runtime logic is testable on Linux; the shipped host is
  Windows-only and always takes the DACL path.
- A journal `begin("db.migrate")` failure is unrecoverable (intent
  cannot be recorded); a `complete()` failure after a successful
  migration only degrades (the migration is durable in SQLite and
  the stale record is recovered next start).
- `record_*` after `shutdown()` refuses with
  `kStorageIoFailed` instead of writing through a closing stack.
- The `host.storage_status` payload carries notes as one
  newline-joined string because qcore-json has no arrays.
- `main`'s message-box text conversion now uses
  `MultiByteToWideChar(CP_UTF8)` so Arabic paths in storage error
  messages render correctly.

---

## Step 2 — IPC and worker into the host (done, run #176)

The host launches and supervises `qassimz-ipc-worker` for real:
job-object-contained process, versioned handshake with client
identity verification, bounded restart with backoff, and ordered
shutdown inside the existing teardown watchdog. A worker crash
never takes the host down; the worker state is visible at startup
and on every change.

### Design

`qcore::host::worker_supervisor` (new) owns a dedicated pump
thread; every channel, transport, router, job-object and
child-process call happens on that thread, per
`docs/IPC_THREADING_CONTRACT.md`. Other threads talk to it only
through a mutex-guarded mailbox (commands) and a mutex-guarded
status snapshot — no channel or transport call ever crosses
threads. `stop()` joins the pump thread before any member
destructs; within a launch the transport is destroyed before the
channel, as the contract requires.

Per launch (pump thread): a fresh session token is minted
(`cng_token_source`), hex-encoded into the worker's environment
(`QASSIMZ_IPC_TOKEN`, scrubbed by the worker after reading; never
on the command line), together with `QASSIMZ_IPC_HOST_PID`. The
worker is launched suspended into a job object
(`KILL_ON_JOB_CLOSE | DIE_ON_UNHANDLED_EXCEPTION`, breakaway
never permitted — the flags are pinned by
`IpcTransportTest.JobLimitFlagsHardened`), assigned, then
resumed. The supervisor's job also carries
`JOB_OBJECT_LIMIT_ACTIVE_PROCESS` with a limit of **1** (via the
new defaulted `job_object_options` in qcore-ipc): the worker
fills the job by itself, so it cannot spawn children of its own
— a spawn attempt from inside the worker fails, pinned by
`WorkerSupervisor.WorkerCannotSpawnChildren`. Identity
verification on every connection: the transport checks the
connecting client's PID against the launched worker's PID
(`GetNamedPipeClientProcessId`, mismatch →
`kIpcPeerMismatch`), the pipe DACL admits only the current
user's SID, and the session token proves the peer is the
process this launch started — PID alone could be squatted in
the launch window, the token cannot. The worker must exist before the pipe server can bind
its PID, so launch precedes pipe creation; the worker's client
connect waits for the pipe. A fresh channel + transport pair is
created per launch: `peer_role = worker`, a `default_authorizer`
with **empty allowlists** (the worker may call no host request
types and send no events — the production posture), a fixed token
source holding the launch token (wiped on destruction), and
`expected_peer_pid` set to the worker PID. After the handshake
completes, the supervisor sends `worker.ping` and requires its
payload echoed back before declaring the worker `running` — a
handshake alone is not liveness.

Supervision policy (`src/supervision_policy.hpp`, pure and
unit-tested): at most **5 restarts** after consecutive failures;
backoff **250 ms × 2^(failures−1), capped at 5000 ms**; a
connection that stays up **≥ 10000 ms** resets the failure
count. States: `stopped`, `starting`, `running`, `restarting`,
`failed`, `stopping`. Exhausting the budget enters the terminal
`failed` state (until an explicit `start()` begins a fresh
cycle): the host keeps running with the failure visible — never
a silent crash loop, never a host exit. Handshake failures
surface named errors in the status: deadline expiry →
`kIpcTimeout`, wrong protocol version →
`kIpcUnsupportedVersion`, wrong token → `kIpcInvalidToken`,
worker death → `kIpcNotConnected` with the exit code. Calls
issued while the worker is not running fail fast with
`kIpcNotConnected` instead of waiting out a backoff; a call in
flight when the worker dies completes exactly once with
`kIpcNotConnected`.

### Host wiring

`host_options.enable_worker` (default false; the shipped app
sets it true) starts the supervisor inside `host::create`
**after** storage opens — the instance lock refuses a second
instance before any worker launches. `create()` waits a bounded
time (handshake timeout + 2 s) for the first outcome; `running`
proceeds, anything else logs and proceeds degraded (the worker
is a degradable feature; storage failures still refuse startup).
`host::worker_status()` exposes the state; the UI receives
`host.worker_status` at running and on every change (polled on
the existing memory timer — no cross-thread callback into the UI
thread). The app's startup warning box lists worker degradation
next to storage notes. A worker that reaches `failed` **after**
startup is visible the same way: `host_options.on_worker_failed`
fires once per failure episode from the timer poll (UI thread),
and the app shows one warning box with the state and last error
(`WorkerFailureAfterStartupNotifiesOnce` pins the once-per-
episode latch). Supervisor log-sink failures are counted in
`worker_status.dropped_log_lines` and carried in the bridge
event, never swallowed.

Ordered shutdown is **channel → worker → webview → storage**:
a new `worker_stop` step in the existing teardown watchdog runs
before `webview_close`; the supervisor sends `worker.shutdown`,
waits a bounded 2 s for exit, terminates if still running,
closes the job, and joins its thread. The startup-abort paths
stop the worker in `run()`'s post-loop cleanup at the same
relative position; the host destructor stops it defensively.
`WM_ENDSESSION` deliberately does not stop the worker: the
job's kill-on-close terminates it when the process dies, and
the bounded session-end window is better spent flushing logs.

### Worker app

`worker.ping` (echo payload) and `worker.shutdown` (reply
"bye", drain, exit 0) are production handlers, registered in
every build (`production_handlers.hpp`). Two worker targets
exist (D-04): `qassimz-ipc-worker`, the shipping worker —
`QASSIMZ_TESTING` is never defined for it, so it carries only
the production surface — and `qassimz-ipc-worker-test`, the
test-only worker that carries `demo.*` and accepts the
`QASSIMZ_WORKER_TEST_MODE` fault modes for the supervisor
tests: `exit-immediately`, `never-handshake`, `wrong-version`
(raw pipe frame with version byte 2 — the channel cannot
produce one, it always speaks v1 and auto-answers), and
`bad-token`. The CI `prod-worker` job builds the production
preset (`windows-msvc-release-prod`, `QASSIMZ_BUILD_TESTS=OFF`),
hardening-checks that exe (CFG/CET), and runs
`.github/scripts/check_prod_worker.py` on it to prove no test
surface ships.

### Tests

`engine/qcore-host/tests/test_worker_supervisor.cpp` — every
test names the failure it catches: pure policy arithmetic
(backoff sequence + cap, budget exhaustion, stability reset);
worker killed mid-request fails the request exactly once and
restarts to a working ping; never-handshake worker times out
with `kIpcTimeout` instead of hanging; wrong version rejected
with `kIpcUnsupportedVersion`; wrong token rejected with
`kIpcInvalidToken`; crash loop stops at exactly the restart cap
and a fresh `start()` begins a new cycle; shutdown with a
request in flight is bounded, completes the callback once, and
leaves no worker process; API misuse (stop/call/wait before
start, double start) fails fast; a second host instance is
refused by the storage lock before any worker launches, then
succeeds without the lock, runs its worker, and tears it down
without orphaning the process; the job's active-process limit
option reaches the kernel flags (and stays out of the default
flag set); a spawn attempt from inside the supervised worker is
blocked by the one-process job limit; and a worker failure
after startup notifies the app exactly once per episode.

### Judgment calls

- The channel's built-in reconnect is disabled
  (`reconnect_max_attempts = 0`): the supervisor is the single
  restart authority, so backoff, cap and state live in exactly
  one place. A closed channel is a launch failure like any
  other.
- Launch precedes pipe creation because the transport's
  mandatory PID check needs the worker PID before the server
  accepts a client; the worker's connect waits for the pipe.
- `call()` callbacks run on the pump thread (documented in the
  header); when no pump thread exists the callback runs on the
  calling thread with `kIpcNotConnected` — the only
  caller-thread completion, and it never blocks.
- The handshake-timeout rename: when the channel closes at its
  handshake deadline the transport reports `kIpcNotConnected`;
  the supervisor surfaces `kIpcTimeout` when the close happened
  at or after the deadline, so the named error matches the
  cause.
- `host_worker_status` carries `worker_pid` for diagnostics and
  for tests that must prove no worker survives teardown.

## Step 3 — security wiring into the production path (done, run #176)

The Phase 05 security primitives now run on real paths: the
worker binary is verified before every launch, the rollback
guard persists through `qcore-storage`, and the host identity
secret lives in the DPAPI-protected settings store. Every
failure is user-visible under the Step 1 rule: startup
failures ride the startup surface (storage notes plus
`worker_status().failure_reason`, which distinguishes
"requested but failed to create/start" from "never
requested"), and failures after the host reaches `running` —
a worker failure episode or a storage error recorded at
runtime — are delivered once per episode through the
`host.degradation` bridge event and the app's `on_degraded`
callback, posted through the window message loop so no UI is
ever shown from inside the timer poll that detected them.

### Storage meets security

`storage_runtime` opens `persistent_rollback_guard` at
`<root>/rollback-state.qsec` after settings and before the
database — signature verification must not depend on database
availability (the guard is an independent DPAPI-protected file,
Phase 05 decision D7), and a corrupt database must not take
worker-manifest verification down with it. Guard open failure
is unrecoverable (fail-closed): running without rollback state
would silently accept rolled-back payloads. The runtime
exposes `rollback_guard()` and `revocation_store()` — an
adapter over the guard's `last_revocation_check` /
`record_revocation_check`, so Authenticode's D2 offline policy
reads and records through the same atomic persistence (record
failures propagate; Authenticode treats recording as
best-effort bookkeeping). This is the first place storage and
security meet in production code.

`host_identity_secret()` load-or-creates a 32-byte secret in
settings under `host_identity` (DPAPI envelope via
`set_secret`/`get_secret`; minted with CNG `BCryptGenRandom`,
the project's production RNG). Creation records an info note;
an envelope/DPAPI failure degrades visibly with the error code
and is **never** silently regenerated — regeneration would
mask tampering or profile corruption. The host derives the
worker pipe name from the secret
(`SHA-256(seed || launch counter)`, first 16 hex chars); when
the secret is unavailable the supervisor falls back to a
random pipe suffix with the degraded note in view.

### Worker binary verification

Before every launch (pump thread, before any process exists),
with `require_signed_worker` at its secure default, the worker
is trusted by **either** of two roots (Order 52), then the
signed manifest is verified:

1. **Content hash pin** — the build computes the SHA-256 of
   the worker executable it just built and writes it into the
   generated header `qassimz_worker_digest.h`, which the host
   compiles in. The pin is a build output of the worker target
   itself, so it can never go stale against the shipped worker,
   and the host cannot build before the pin exists. At launch
   the host hashes the worker file on disk and compares in
   constant time. **Releases ship unsigned and are trusted by
   this content hash** — no code-signing certificate is needed
   to ship.
2. **Authenticode (alternative)** — `verify_authenticode_file`
   against the pinned signer thumbprint
   (`host_options.worker_signer_thumbprint`) with the storage
   revocation store feeding the D2 policy. A certificate is
   optional: buying one later needs no code change, and it only
   affects the Windows unknown-publisher prompt, not trust. No
   thumbprint configured → the Authenticode root simply does
   not vouch (terminal `kSecurityNotConfigured` when no pin is
   configured either).
3. **Signed manifest** — `worker-manifest.json`
   (`{"version": <int>, "sha256": "<hex>"}`, strict shape:
   exactly those two keys) and `worker-manifest.sig` (raw
   64-byte Ed25519 signature, payload type `worker-manifest`)
   beside the exe. The exe's SHA-256 must match the manifest
   (checked before verify-and-commit, so a hash-mismatched
   manifest cannot consume its version), then
   `verify_and_commit_pinned_payload` verifies against the
   pinned production keys and commits the version through the
   persistent rollback guard.

If the digest does not match the pin and no approved signature
vouches for the file, the launch fails with
`kSecurityWorkerIntegrityMismatch` (2020) and the log records
the expected and actual digests. A missing or unreadable worker
file is rejected before either root is consulted.

Development override: building with
`QASSIMZ_ALLOW_UNSIGNED_WORKER=ON` makes the host start the
worker without either trust root, logging one loud warning
containing `UNSIGNED`. It exists for local development only:
the release presets force it OFF and configuring it ON in a
release configuration fails the build, so it is never present
in a release artifact.

Verification failure is **terminal**: the worker never spawns,
no restart budget is consumed (the failure is deterministic
for this exe/manifest pair), and the state is `failed` with
the real security error. Launch semantics differ from update
semantics: re-verifying the same installed version on every
host start must succeed, so a launch adapter over the guard
accepts version == highest committed (the signature is still
verified on every launch), rejects lower versions as
rollbacks, and commits higher versions through the guard's
atomic persist. The persistent guard itself is unchanged.

`require_signed_worker = false` is the explicit test/embedder
opt-out (the unsigned test worker); the supervisor logs it
once per cycle. The shipped app never sets it. Signed
verification needs the storage guard: `enable_worker` with
`require_signed_worker` but no `storage_root` leaves the
worker down with a logged supervisor-creation failure — an
in-memory guard would silently defeat rollback persistence.

### Tests

Manifest gate (portable, `test_worker_supervisor.cpp`): valid
manifest verifies and commits; the same version relaunches;
wrong-key signature rejected without committing; SHA mismatch
rejected without consuming the version; rolled-back version
rejected; malformed manifests (extra/missing keys, version 0,
fractional version, bad hex, short signature) fail closed.
Supervisor gates (Windows): unsigned worker rejected before
spawn (security error, no PID, no restart loop); missing
thumbprint with no digest pin fails closed with
`kSecurityNotConfigured`; missing manifest is a terminal named
failure; a test-signed worker launches, commits version 1, and
relaunches. Order 52 gates (Windows): a worker matching the
digest pin launches with no thumbprint configured; one flipped
byte is rejected with `kSecurityWorkerIntegrityMismatch`; a
missing worker file is rejected; an Authenticode-approved
worker launches when the pin does not match; the unsigned
override is compiled out in release builds. Storage
(`test_storage_runtime.cpp`): guard opens with the runtime
(no versions, no revocation timestamp on a fresh root); DPAPI
identity failure surfaces as an error plus a visible degraded
note with the stored envelope untouched (off Windows:
`kUnsupported` surfaces the same way); guard state survives a
runtime restart; a rolled-back manifest version is rejected
after restart while the installed version still verifies.

### Judgment calls

- The manifest SHA-256 comparison runs before
  verify-and-commit: a manifest whose hash does not describe
  this executable must not burn its version number. The order
  cannot weaken verification — the hash field is only trusted
  after the signature verifies, and a forged manifest with a
  matching hash still fails the signature check.
- The launch rollback adapter lives in `qcore-host`
  (`worker_manifest.hpp`), not in `qcore-security`: launch
  semantics are a host policy, and the Phase 05 guard contract
  (strictly-greater, for payload application) is unchanged.
- Manifest file reads are bounded (manifest 64 KiB, signature
  4 KiB, exe 256 MiB sanity cap) and missing files are named
  in the error.
- The identity secret's bytes are copied into the supervisor
  options as the pipe-name seed. The seed is a name-derivation
  input, not a credential — the pipe DACL, PID binding, and
  session token remain the security boundary.
- Issues #33/#34/#35 are untouched: runtime revocation
  invocation, runtime key rejection, and the 30-day cap stay
  deferred to the updater phase. Authenticode revocation
  checking here is the existing Phase 05 D2 policy, not #33.

## Step 4 — Phase 05 close-out test gaps (complete; 4.1, 4.2 and 4.4 closed on hosted CI; GAP-02 open)

Phase 05 §9 recorded coverage gaps as open instead of claiming
them. Step 4 closes 4.1, 4.2, 4.3, 4.4 and 4.5 on hosted CI —
never a silent skip, never a weakened assertion — while keeping
GAP-02 (the real Microsoft Defender on-access lock on
`MoveFileExW`) explicitly open because it requires the owner's PC
(Issue #26). Items use the 4.1–4.6 numbering everywhere.

| Item | Status | Evidence / un-defer condition |
|---|---|---|
| 4.1 Credential Manager, non-admin | done | Hosted runners are administrators with UAC disabled, so CI creates a throwaway local standard account and runs `qcore-security-standard-user-tests` under its token with a loaded profile (`.github/scripts/run_as_standard_user.ps1`, `Start-Process -Credential -LoadUserProfile` = CreateProcessWithLogonW + LOGON_WITH_PROFILE). The suite asserts `!process_is_elevated()` and pins write/read/delete plus the `kNotFound` failure path; the step pins the exact pass count because this run is outside ctest and produces no JUnit. |
| 4.2 App-dir DLL probe, non-admin | done | Same standard-user run as 4.1 (`AppdirDllStandardUserTest.*`, two tests): with the process non-elevated and `harden_dll_loading(system32_and_application_dir)` applied, the bare-name app-dir load of `qcore_probe_dll.dll` succeeds and returns 42, and `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_SYSTEM32)` still fails with `ERROR_MOD_NOT_FOUND`. The exe directory is granted `BUILTIN\Users:(OI)(CI)RX` by SID so the probe DLL is readable by the test account. |
| 4.3 Delay-load DLL + subfolder case | done | Subfolder case was already pinned by `security-appdir-dll-load-subdir-negative` (GAP-01). Delay-load: `security-appdir-dll-load-delayload` loads `qcore_probe_delayload.dll` by bare name — delay-loaded USER32 import bound on first use, forwarded export resolved to `KERNEL32.GetTickCount64`; `security-appdir-dll-load-delayload-negative` proves a CWD-only copy still fails with `ERROR_MOD_NOT_FOUND`. |
| 4.4 Real `sleep_ms` timing | done | Two wall-clock tests on the production backend (`test_storage_sleep_timing.cpp`): `ProductionBackendSleepWaitsAtLeastTheRequest` (5 x 100 ms, every sample >= request - 2 ms, median <= 3x as a sanity ceiling only) and `AtomicReplaceRetrySleepsRealTimeUnderARealLock` (a holder refusing FILE_SHARE_DELETE forces real replace retries; elapsed >= first_backoff_ms). Lower bounds only: precision/accuracy claims stay out, and the real Defender lock stays GAP-02. Windows-only, so Linux counts do not move. |
| 4.5 Two-process lock test | done | 4.5a: `detail::store_file_lock::acquire(path, backend)` seam (detail namespace only, no public header change); `LockRetrySequenceThroughFakeBackend` (4 attempts, sleeps {5,5,5}) and `LockRetryExhaustionNamesAlreadyRunning` (100 attempts, 99×5 ms, `kStorageAlreadyRunning`). 4.5b: `RollbackStoreTest.RollbackLockExcludesSecondProcess` (runs once, through gtest discovery) — a real holder process (`qcore-storage-lock-holder`, holds until stdin EOF, 60 s safety bound) holds the rollback lock; the test process exhausts the retry budget against it and acquires after the holder exits; the holder is stopped on every path. |
| 4.6 Mark what CI cannot run | done | This section, the Phase 05 §9 updates (4.1, 4.2, 4.3b and 4.4 closed on hosted CI; GAP-02 kept open for the owner's PC / Issue #26), and the PR body table. `QASSIMZ_STANDARD_USER_TESTS` is OFF by default so the standard-user suites are compiled and run only by the dedicated non-elevated CI step — never a skipped test. |

### Judgment calls

- The 4.5a seam stores the backend pointer in the lock so
  release unlocks through the same backend that locked; the
  production overload passes the real default backend, so
  production behaviour is unchanged.
- The two-process test contends through the fake backend over
  the real `try_lock`: the retry sequence is asserted exactly
  (100 attempts, 99 recorded 5 ms sleeps) without spending
  500 ms of real sleeping per run.
- The delay-load assertions check a real screen metric (>0)
  and a non-zero forwarded tick — values a planted or
  mis-resolved module could not produce — rather than mere
  load success.
