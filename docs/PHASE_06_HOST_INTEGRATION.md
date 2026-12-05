# Phase 06 — HOST INTEGRATION

Status: **Step 1 done** (storage bring-up in the host). Steps 2 and 3
are pending and start only on the owner's word.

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
runner, code-signing certificates. Issues #33, #34, #35 (runtime
revocation pieces) stay open and unimplemented: all three depend on
an update flow that does not exist yet.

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

## Step 2 — IPC and worker into the host (pending)

Job-object launch of `qassimz-ipc-worker`, versioned handshake,
client identity check, router, channel and transport confined to
the pump thread per `docs/IPC_THREADING_CONTRACT.md`, bounded
worker restart with backoff, ordered shutdown with the existing
watchdog extended rather than duplicated, worker crash surviving
in the host with the state visible.

## Step 3 — security wiring into the production path (pending)

Authenticode verification, pinned Ed25519 verification through the
rollback guard, DPAPI credential store — all called from real code
paths rather than only from tests. Rollback guard state persists
through `qcore-storage`.
