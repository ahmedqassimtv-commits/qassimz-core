# QASSIMZ Core — Threat Model

Status: **living document** (established in Phase 05 PR 1; updated with
implementation deltas at every security-relevant PR).

## 1. Protected assets

1. **Session tokens and credentials** — IPC 32-byte session tokens, future
   API/auth tokens, and secret-typed configuration fields.
2. **User settings and local application state** — settings files, recovery
   journals, cache entries, and SQLite databases under `%LOCALAPPDATA%`.
3. **Signed payloads and trust anchors** — update/configuration payloads, the
   pinned Ed25519 public key, and pinned Authenticode publisher thumbprints.
4. **Host ↔ worker IPC sessions** — Named Pipe transport and authenticated
   request/response traffic between the host and worker processes.
5. **Execution and file-load integrity** — DLLs loaded by shipped executables,
   files opened inside data roots, and verified binaries.

## 2. Threat actors

- **A1 — Another local user (different Windows SID)** on the same machine:
  attempts to read user data/secrets, plant files in shared/data locations, or
  connect to another user's IPC Named Pipe.
- **A2 — Same-user malware / compromised same-user process:** runs under the
  same Windows user account and SID.
  - **Honest security boundary:** DPAPI `CurrentUser` and per-user DACLs do
    **not** stop A2 because A2 executes with the user's own token and DPAPI
    keys. Full resistance against A2 is an explicit **non-goal** for Phase 05.
  - **Implemented A2 mitigations (exposure minimization only):** never persist
    secrets in plaintext files, logs, breadcrumbs, crash JSON reports, or
    minidumps; minimize secret lifetime in heap-backed `secret_buffer` zeroed
    with `SecureZeroMemory`; require Ed25519 + Authenticode verification so A2
    cannot forge signed payloads or binaries.
- **A3 — Network attacker:** attempts MITM, forged payloads, or replay/rollback
  to older signed payloads over any future download/update channel.
- **A4 — Malicious filesystem content:** symlinks, NTFS junctions, `../` path
  traversal, 8.3 short-name aliases, pre-created files/directories with weak
  ACLs, or DLLs planted in the current working directory (CWD).
- **A5 — Operational accidents:** sudden power loss mid-write, disk full
  (`ERROR_DISK_FULL`), Windows Defender transient locks
  (`ERROR_SHARING_VIOLATION` / `ERROR_ACCESS_DENIED`), concurrent multi-instance
  races, or on-disk settings/cache/database corruption.

## 3. Trust boundaries

- **Process boundary (Host ↔ Worker IPC):** Named Pipe server/client boundary
  hardened by `FILE_FLAG_FIRST_PIPE_INSTANCE`, `PIPE_REJECT_REMOTE_CLIENTS`,
  current-user-only pipe DACL, bidirectional PID checks, client token SID
  verification, and constant-time 32-byte session token comparison.
- **Filesystem boundary:** all paths and files read from disk are untrusted
  until verified (no reparse point, handle-canonical path containment within
  allowed root, protected per-user DACL, integrity hash/signature, schema
  version check).
- **Payload / binary boundary:** all external payloads and binaries are
  untrusted until Ed25519 (with domain separation and monotonic rollback guard)
  and/or Authenticode (`WinVerifyTrust` via open `hFile` + publisher pinning)
  succeed.
- **Memory & diagnostic output boundary:** secrets exist only inside
  `secret_buffer` (heap-allocated, zeroed via `SecureZeroMemory`); OS buffers
  returned by DPAPI or Credential Manager are zeroed before `LocalFree` /
  `CredFree`. Diagnostic logs, breadcrumbs, crash JSON reports, and `.dmp`
  crash dumps must never contain secret bytes (and any future crash-upload
  pipeline must enforce redaction policy before leaving the machine).

## 4. Threats → mitigations → implementation mapping

| Threat | Actor | Mitigation | Target PR |
|---|---|---|---|
| DLL planting in CWD / import search hijack | A4 | `/DEPENDENTLOADFLAG:0x800` (`qassimz-ipc-worker`, `qcore-crash-test`) and `/DEPENDENTLOADFLAG:0xA00` (`qassimz-host`, which ships side-by-side `WebView2Loader.dll` in a non-user-writable install dir) + `harden_dll_loading()` as the first statement of every entry point (`wWinMain`/`wmain`/`main`) | Phase 05 PR 1 |
| Other local user reads app data or secrets | A1 | Protected DACL (`PROTECTED_DACL_SECURITY_INFORMATION`, `FILE_ALL_ACCESS` with `OBJECT_INHERIT_ACE \| CONTAINER_INHERIT_ACE`) applied via handle-based `SetSecurityInfo` in `secure_data_directory()` granting access exclusively to `{current user SID, NT AUTHORITY\SYSTEM (S-1-5-18), BUILTIN\Administrators (S-1-5-32-544)}` (intentional full replacement on app-owned data dirs; preserves Defender/WER/admin access while excluding other local users) | Phase 05 PR 1 |
| Symlink / junction / `../` / 8.3 path escape | A4 | `open_file_no_reparse()` (`FILE_FLAG_OPEN_REPARSE_POINT` + `FileBasicInfo` reparse check) + `final_path_of_handle()` (`GetFinalPathNameByHandleW`) + component-wise `is_path_within()` | Phase 05 PR 1 |
| IPC client impersonation / timing leak | A1 / A2 | Unconditional `inspect_pipe_client()` + `decide_pipe_client()` (readable token + current-user SID always enforced; PID also enforced whenever `expected_pid != 0`) + `constant_time_equal()` for session token verification | Phase 05 PR 1 |
| Secret theft from disk | A1 | DPAPI `CurrentUser` in versioned `QSEC` envelope with app entropy + Windows Credential Manager; zero plaintext secrets on disk | Phase 05 PR 2 |
| Secret leakage via logs, breadcrumbs, or crash dumps | A2 / A5 | `secret_buffer` (`SecureZeroMemory`, heap-only, no implicit conversions/printing) + secret-leak canary test scanning logs, breadcrumbs, crash JSON, and real `.dmp` | Phase 05 PR 2 |
| Forged or rolled-back signed payloads | A3 | Ed25519 (`libsodium`) with pinned production key (SEC-05 ceremony completed 2026-12-04), domain separation prefix, and monotonic rollback counter persisted **before** payload use | Phase 05 PR 2 + PR 4 |
| Tampered binary / TOCTOU swap | A3 / A4 | `WinVerifyTrust` on open `hFile`, constant-time thumbprint pinning, cache-only revocation capped at 30 days offline then fail-closed | Phase 05 PR 2 + PR 4 |
| Torn writes / power loss / Defender lock | A5 | Same-directory temp file → `FlushFileBuffers` → close → `MoveFileExW(REPLACE_EXISTING \| WRITE_THROUGH)` with bounded sharing-violation retry + orphan cleanup | Phase 05 PR 3 |
| Concurrent multi-instance state corruption | A5 | Exclusive non-blocking `LockFileEx` instance lock held for process lifetime | Phase 05 PR 3 |
| Corrupted settings or cache | A5 | Backup rotation + CRC32 recovery journal for settings; per-entry SHA-256 + LRU quota for cache (corrupt entry = silent miss + delete) | Phase 05 PR 3 |
| Database corruption or schema downgrade | A4 / A5 | SQLite `WAL` + `synchronous=FULL` + `foreign_keys=ON` + `busy_timeout=5000` (all read-back verified), pre-migration backup, transactional migrations, fail-closed on `user_version > supported` | Phase 05 PR 4 |

## 5. Accepted residual risks

1. **A2 (same-user malware):** can decrypt DPAPI `CurrentUser` blobs, read
   user-owned files, inspect same-user process memory/environment, or tamper
   with on-disk rollback counter files. Documented boundary; out of scope for
   a standard-privilege desktop process.
2. **Offline revocation window (D2):** pinned Authenticode certificates are
   accepted when revocation servers are unreachable for up to 30 days since
   the last successful revocation check, trading a bounded revocation window
   for offline availability (revisited when the updater lands).
3. **`qassimz-host` install directory requirement:** because `qassimz-host`
   imports `WebView2Loader.dll` side-by-side (`/DEPENDENTLOADFLAG:0xA00`), the
   packaged installer MUST place `qassimz-host.exe` in a directory not writable
   by standard users (e.g. `Program Files`).
4. **ASan builds omit `/DEPENDENTLOADFLAG`:** test-only `QASSIMZ_ENABLE_ASAN`
   builds skip the linker load flag so MSVC's dynamic ASan runtime DLL can load
   from the VS toolset PATH; shipped Debug/Release binaries always carry the
   flag.
5. **Worker privilege level (pre-Phase 06):** Phase 04 workers currently run
   under the same user token with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE` |
   `JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION` (breakaway never permitted;
   lifetime isolation, not AppContainer/restricted-token sandboxing); deeper
   worker sandboxing belongs to the Phase 06 worker contract.

6. **Host bridge error surface (HOST-01/HOST-04):** bridge error
   responses to the web carry one fixed generic message per
   error code; internal detail stays in the local log. The
   bridge overload without an explicit `security_policy` denies
   all origins.
7. **Frame navigation (HOST-02):** iframe navigations are
   hooked to the same navigation policy as top-level
   navigations (`is_frame_navigation_allowed` delegates to
   `is_navigation_allowed`); a frame gets no extra allowance.
8. **WebView2 profile isolation (HOST-03):** an empty
   `user_data_folder` fails startup closed instead of falling
   back to the shared default Edge profile.
9. **DLL search subdirectories (GAP-01):** `APPLICATION_DIR`
   (0xA00) covers the executable directory only; DLLs in
   subdirectories are not loaded by bare name. Pinned by the
   `security-appdir-dll-load-subdir-negative` probe.
10. **`settings_store::save()` check-to-write TOCTOU window:**
    `save()` runs `symlink_status()`, `exists()`, `read_text_file()`
    for the `.bak` copy, and then `write_file_atomic()` as separate
    operations. The read path is protected by `O_NOFOLLOW` / no-reparse
    and containment, but the check and the final atomic replace are
    separate in time. Under the single-user threat model, any actor
    able to race the data directory between those calls is already a
    same-user attacker (A2, item 1 above), so this TOCTOU window is an
    explicitly accepted residual risk.

## 6. Signing key ceremony, custody, rotation, revocation (SEC-05)

Payload signatures (update manifests and similar) are Ed25519,
verified against a pinned accepted-key list in
`engine/qcore-security/src/signature.cpp`. Two independent keypairs
exist, both generated by the owner offline:

- **Signing keypair(s).** The private key signs payloads. It lives
  only on the owner's machine, with encrypted offline backups in
  two separate locations. It is never committed, never sent through
  chat or email, and never stored in plaintext cloud storage. Only
  the 32-byte public key is embedded in the source.
- **Revocation keypair.** A separate keypair whose private half is
  kept offline and never signs payloads. Only it can authorize a
  `revocation` payload. Its public key is pinned separately; a
  signing-key signature on a revocation payload is rejected.

**Ceremony (completed 2026-12-04).** The owner generated both
keypairs offline on his own machine (OpenSSL
`genpkey -algorithm ed25519`, private keys passphrase-encrypted)
and supplied only the two public keys (64 hex chars each). Both
are pinned in `signature.cpp`: signing key in slot 0 of the
accepted list (slot 1 remains all-zero for rotation overlap),
revocation key in its own slot. `kSecurityNotConfigured` now
applies only if every accepted slot were zero again (it is not);
test keys are never accepted by the pinned path.

### Implemented now (in code, tested)

- Worker launch verification (Phase 06 Step 3): before every
  launch the host verifies the worker binary — Authenticode
  signature against the pinned signer thumbprint, then the
  signed worker manifest (Ed25519 through the pinned
  production keys, exe SHA-256) committed through the
  persistent rollback guard in `qcore-storage`
  (`rollback-state.qsec`). A lower manifest version than the
  highest launched is rejected as a rollback; re-verifying
  the installed version is accepted. No signer thumbprint is
  configured yet (no code-signing certificate), so the worker
  currently fails closed with `kSecurityNotConfigured`.
- Accepted-key list with two slots for rotation overlap; a
  signature verifies under any usable accepted key.
- Revoked-key list: a revoked key's signatures are rejected even
  while it also sits in the accepted list. When every accepted
  key is revoked, verification reports `kSecurityKeyRevoked`
  (distinct from `kSecurityNotConfigured`).
- `verify_revocation_payload`: a `revocation` payload verifies
  only under the revocation key, with monotonic revocation
  versions under the rollback guard (an old revocation cannot be
  replayed to un-revoke).
- Rotation procedure: add the new key to the accepted list, ship;
  then move the old key to the revoked list, ship again. Each step
  is a normal release — no runtime key distribution exists yet
  (see Deferred).

### Deferred (tracked as separate Issues; NOT in code today)

- **Runtime revocation invocation.** Nothing in the running app
  calls `verify_revocation_payload` yet: there is no revocation
  fetch/apply path in the update flow. The verification primitive
  exists and is tested; wiring it into the updater is deferred.
- **Key rejection without a new build.** Today a key stops being
  trusted only when a release ships with it moved to the revoked
  list. Runtime distribution of revocation records (fetch, store,
  enforce) is deferred, so a compromised key remains trusted by
  already-shipped builds until they update.
- **30-day offline cap (Phase 05 decision D2).** The policy —
  clients offline for more than 30 days fail closed on signed
  payloads until a fresh revocation check succeeds — is decided
  but not implemented: no last-check timestamp is stored or
  enforced today.

**Compromise response today.** Ship a release that moves the
compromised key to the revoked list (and adds its replacement).
The revocation-key path above becomes the fast path only when the
deferred runtime wiring lands.

**Loss.** If the signing private key and both backups are lost,
signing stops until rotation: generate a new keypair, pin it via
an app update signed through the platform's normal code-signing
path, and revoke the lost key in the same release. Loss of the
revocation private key removes the future fast revocation path;
rotation through a normal release remains available.
