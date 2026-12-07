# Changelog

## 0.3.0 - 2026-12-07

Everything since `v0.2.1` (`bbd85f4`, 2026-12-03). Phase 05 and Phase 06 are
closed; the engine is declared closed with two accepted owner-PC checks
and the updater-phase deferrals in `docs/ACCEPTED_OPEN_ITEMS.md`.

### Summary

- **Phase 05, Security & Storage** (tag `phase-05-complete`): the
  `qcore-security` and `qcore-storage` libraries, below.
- **Phase 06, Host integration** (tag `phase-06-complete`, PR #40, plus
  PR #47): storage, worker supervision and worker-binary verification
  live in the host; Step 4 gaps 4.1, 4.2 and 4.4 closed on hosted CI.
- **Findings batches:** the engine audit findings and review findings
  were fixed in batches (PRs #41 to #44, #49, #51 to #56, #65, #66, #68
  to #70), including host and storage hardening (F-10, F-11, F-12,
  F-14, F-15, F-17), toolchain drift (F-08, F-09), portability and
  `-Werror` (F-01, F-02, F-06), and the low-severity findings batch
  (L-01, L-02, L-17).
- **Worker trust root:** the worker is trusted by a build-generated
  SHA-256 content pin, with Authenticode as an alternative (PR #57,
  Order 52). No code-signing certificate is required to ship.
- **Shell crash dialog:** the host registers `host.get_crash_notice`,
  `host.open_crash_folder` and `host.ack_crash_notice` (PR #60).
- **CI gates:** sharded clang-tidy and `/analyze` (PRs #45, #67), gate
  fixes and honesty batches (PRs #48, #51), the standard-user CI step
  for Credential Manager and the app-dir DLL probe, and the engine
  change register gate (`docs/ENGINE_CHANGE_REGISTER.md`,
  `.github/scripts/check_engine_register.py`, PR #63 carried by PR #71).
- **Docs:** `docs/ENGINE_API.md` (new public API index),
  `docs/ACCEPTED_OPEN_ITEMS.md`, the Phase 06 exit gate, bulk-transfer
  design (`docs/QCORE_BULK_TRANSFER_DESIGN.md`) and the ANE research
  set, README and Phase 05 corrections.
- **Version:** 0.2.1 to 0.3.0 in the six files named by
  `docs/PHASE_03_FOUNDATION_AND_HOST.md` §8.

### Corrections to earlier entries

- The `qassimz-smoke` entry below says it verifies atomic-write
  behavior under real Defender. The Defender-lock steps (1 and 2 of
  `docs/DEFENDER_SMOKE_PLAN.md`) have not been run; only the DPAPI
  second-user check was (Issue #26, 2026-12-05). GAP-02 stays open.
- The Phase 06 Step 3 entry below says the shipped app fails the
  worker closed with `kSecurityNotConfigured` until a signer
  thumbprint exists. Since PR #57 the worker is trusted by its content
  hash pin; `kSecurityWorkerIntegrityMismatch` (2020) is the failure
  for a worker that matches neither the pin nor a pinned signature.


### Added

- **Phase 05 — Security & Storage (closed 2026-12-03):** new
  `qcore-security` library (process/DLL hardening, handle-based
  path containment, IPC peer identity, DPAPI CurrentUser
  envelopes, Credential Manager store, Ed25519 signature
  verification with rollback guard, Authenticode publisher
  pinning) and new `qcore-storage` library (atomic file writes
  with Defender-lock retry, single-instance lock, recovery
  journal, schema-versioned settings with DPAPI-protected secret
  fields, verified cache, SQLite wrapper with transactional
  migrations and fail-closed downgrade rejection, persistent
  rollback/revocation store). Crash dumps are scanned by a
  secret-leak canary test.
- **SEC-05 key ceremony (2026-12-04):** production Ed25519
  signing and revocation public keys pinned
  (`kProductionPinnedPublicKeys` accepted-key list plus a
  separate offline revocation key); revoked keys are rejected
  with `kSecurityKeyRevoked`. Runtime revocation wiring remains
  deferred (Issues #33, #34, #35).
- **Manual smoke binary `qassimz-smoke`** (not shipped): verifies
  atomic-write behavior under real Defender and DPAPI behavior
  under standard users, including the second-user fail-closed
  check (Issue #26).
- **Phase 06 Step 1 — storage live in the host:** `qcore-host`
  opens and owns the storage stack at startup; unrecoverable
  failures exit with the error shown, recoverable ones run in a
  visible degraded mode.
- **Phase 06 Step 2 — worker live in the host:** `qcore-host`
  launches and supervises `qassimz-ipc-worker`
  (`worker_supervisor`: job-object containment with
  kill-on-close and a one-process limit (the worker cannot
  spawn children), per-launch session token, PID + SID identity
  verification, versioned handshake proven by `worker.ping`,
  bounded restart — 5 restarts, 250 ms doubling backoff capped
  at 5 s, 10 s stability reset). Worker failures surface named
  errors (`kIpcTimeout`, `kIpcUnsupportedVersion`,
  `kIpcInvalidToken`) and degrade visibly via the
  `host.worker_status` bridge event instead of taking the host
  down; a post-startup worker failure
  notifies the app once per episode (warning box); shutdown
  is ordered channel → worker → webview →
  storage inside the existing teardown watchdog. The worker
  gains production `worker.ping` / `worker.shutdown` handlers
  (`demo.*` stays testing-only).
- **Phase 06 Step 3 — security wired into real paths:** the
  storage runtime opens the persistent rollback guard
  (`rollback-state.qsec`, before the database so verification
  never depends on database availability) and exposes it plus
  a revocation-timestamp adapter; the host identity secret is
  a DPAPI-protected settings field (created once, never
  silently regenerated — failures degrade visibly) and seeds
  the worker pipe name. Before every launch the supervisor
  verifies the worker binary: Authenticode against the pinned
  signer thumbprint, then the signed `worker-manifest.json`
  (Ed25519 through the pinned production keys, exe SHA-256,
  rollback guard with launch semantics — same version
  relaunches, lower is a rollback). Verification failure is
  terminal: no spawn, no restart budget consumed. No signer
  thumbprint is configured yet (no certificate), so the
  shipped app fails the worker closed with
  `kSecurityNotConfigured` until packaging pins one.

### Changed

- **HOST-01 (qcore-host bridge):** error responses to the web now
  carry one fixed generic message per error code. Internal detail
  (parser text, handler messages, echoed type/field names) is
  written to the local log only and never sent to the page.
- **HOST-02 (qcore-host webview):** iframe navigations are now
  hooked (FrameNavigationStarting) to the same navigation policy
  as top-level navigations; frames get no extra allowance.
- **HOST-03 (qcore-host webview):** an empty `user_data_folder`
  now fails `create()` with `kInvalidArgument` instead of falling
  back to the shared default Edge profile with a warning.
- **HOST-04 (qcore-host bridge):** the `handle_incoming(origin,
  raw)` overload without a `security_policy` now denies all
  origins instead of silently applying the default policy.
- **HOST-10 (qcore-host recovery):** the `recovery` constructor
  no longer throws on invalid options (it falls back to the
  defaults); `recovery::create()` is the checked path returning
  `kInvalidArgument`.

- **APP-01 (qassimz-ipc-worker):** the `demo.echo`, `demo.delay`
  and `demo.shutdown` request handlers are now testing-only. They
  register exclusively in `QASSIMZ_TESTING` builds; a production
  worker registers none of them and answers `unknown_type`, so
  there is no shutdown-by-request path in production.
- **APP-04 (qassimz-host):** crash dumps no longer fall back to a
  `crashes` folder beside the executable when `%LOCALAPPDATA%` is
  unavailable. A missing `LOCALAPPDATA` or an over-long dump path
  is now an explicit startup failure with a clear message, and the
  executable directory is never written to.
- **APP-05 (qassimz-host):** the host now holds the
  single-instance lock (`%LOCALAPPDATA%\QASSIMZ.Host\instance.lock`)
  for its lifetime; a second instance exits with an explicit
  "already running" message.
- **APP-02/APP-03 (qassimz-ipc-worker):** the session token is
  removed from the worker's environment after startup and startup
  copies are zeroized; the shutdown drain is bounded (2 s) and
  pump failures during drain exit with code 2 instead of being
  ignored.
