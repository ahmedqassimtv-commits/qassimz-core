# Phase 05 — SECURITY & STORAGE

Status: **CLOSED** — PR #21 merged 2026-12-03 (main run #119 green),
closing the phase. Post-close completion on main: the SEC-05 key
ceremony is done and the production signing and revocation public
keys are pinned (PR #37, 2026-12-04; Issue #25 closed), and the
second-user DPAPI check plus standard-user smoke are done
(Issue #26 closed 2026-12-05; see §9). Design + threat model approved in full by
Instinct (2026-12-03) with six binding amendments (§8) and owner-locked
decisions D1–D8 (§6). Closed baseline: `v0.2.1` on `main`
(`bbd85f496786555668f26bcb3c4d1391941525c5`, CI run #78 7/7 green, tag
`v0.2.1`).

Quality gates are non-negotiable for every PR in this phase: MSVC `/analyze`
zero warnings, `clang-tidy mode=full count=0`, ASan green,
crash-test PASS, testing seams gated by `QASSIMZ_TESTING` in separate test
headers (no ODR risk), and `docs/CI_GUARDRAILS.md` §1–§7 in full.

Numbering note: the Master Spec lists Storage (6) and Security (7) separately;
the executed order governs (as with 03=host, 04=IPC), so this phase combines
both as **Phase 05**. Under decision **D8**, the parked host-integration draft
renumbers to **Phase 06**.

---

## 1. Threat model summary

The living threat model lives in [`docs/THREAT_MODEL.md`](THREAT_MODEL.md).
Key perimeter boundaries enforced in Phase 05:

- **Assets:** session tokens and future credentials/API tokens, user settings
  and SQLite databases, signed payloads + pinned Ed25519 public key +
  Authenticode publisher identity, host↔worker IPC sessions, and file/DLL
  load integrity.
- **Actors:** A1 (other local user, different SID), A2 (same-user malware —
  honestly out of scope for DPAPI CurrentUser / per-user DACLs; mitigated only
  via exposure minimization and signed-update verification), A3 (network
  attacker), A4 (malicious filesystem content: symlinks/junctions/`../`/weak
  ACLs/planted DLLs), A5 (accidents: power loss, disk full, Defender locks,
  multi-instance races, corruption).
- **Memory & dump policy:** secrets live only in heap-backed `secret_buffer`
  zeroed with `SecureZeroMemory` before release; OS buffers from
  `CryptUnprotectData`/`CredReadW` are zeroed before `LocalFree`/`CredFree`;
  no secret bytes may appear in logs, breadcrumbs, crash JSON reports, or
  `.dmp` crash dumps (verified by canary regression test in PR 2).

---

## 2. Modules and header boundaries

Two new static libraries follow the repository's strict isolation rule:
**every public header is pure C++20** (no `<windows.h>`, no `DWORD`/`HANDLE`,
no COM, no `sodium.h`, no `sqlite3.h`). All Win32/vendor details live in
`src/`. All fallible APIs return `qcore::result<T>`.

Error code blocks:
- `qcore-security`: `2000–2099` (`include/qcore/security/errors.hpp`)
- `qcore-storage`: `3000–3099` (lands in PR 3)

`qcore::host::security_policy` (WebView2 host policy, Phase 03/PR C) stays in
`qcore-host`. Nothing in `qcore-security` or `qcore-storage` depends on
`qcore-host`.

### 2.1 `qcore-security` (`engine/qcore-security`)

Public headers (`include/qcore/security/`):

- `errors.hpp` — security error code constants (`2001–2009` in PR 1).
- `process_hardening.hpp` (PR 1) — `dll_search_scope`, `harden_dll_loading()`,
  `secure_data_directory()`, `open_file_options`, `unique_file_handle`
  (pure C++20 opaque RAII handle wrapper), `open_file_no_reparse()`,
  `final_path_of_handle()`, `path_containment_query`, `is_path_within()`,
  `is_handle_within_root()`.
- `ipc_identity.hpp` (PR 1) — `pipe_client_identity`, pure decision seam
  `decide_pipe_client()`, and `inspect_pipe_client(void* native_pipe_handle)`.
- `crypto.hpp` — `constant_time_equal()` in PR 1; `sha256()` (CNG BCrypt)
  added in PR 2.
- `secret_buffer.hpp` (PR 2) — heap-backed, move-only secret holder with
  `SecureZeroMemory` on destruction/reset/move-from; no implicit string/span
  conversions, no printing.
- `dpapi.hpp` (PR 2) — versioned DPAPI CurrentUser envelope (`QSEC` magic,
  version, `entropy_id`, DPAPI blob) with app entropy table and OS-buffer
  zeroing before `LocalFree`.
- `credential_store.hpp` (PR 2) — Windows Credential Manager (`QASSIMZ/<purpose>`)
  with OS-buffer zeroing before `CredFree`.
- `signature.hpp` (PR 2) — Ed25519 via libsodium with domain separation
  (`"QASSIMZ/<type>/v1\0"`), production accepted-key list with a separate
  offline revocation key (ceremony completed 2026-12-04, keys pinned in
  PR #37), test key isolated under `QASSIMZ_TESTING`, and
  rollback guard interface (`record_seen` persisted before payload apply).
- `authenticode.hpp` (PR 2) — `WinVerifyTrust` via open `hFile` (no TOCTOU),
  publisher thumbprint pinning, cache-only revocation capped at 30 days
  offline before fail-closed (D2).

### 2.2 `qcore-storage` (`engine/qcore-storage`, PR 3 + PR 4)

Public headers (`include/qcore/storage/`):

- `atomic_file.hpp` (PR 3) — same-directory temp file, `FlushFileBuffers`,
  close, `MoveFileExW(REPLACE_EXISTING | WRITE_THROUGH)`, bounded Defender
  retry, orphan temp cleanup, test-only `io_ops` fake under `QASSIMZ_TESTING`.
- `instance_lock.hpp` (PR 3) — `LockFileEx` exclusive non-blocking lock.
- `recovery_journal.hpp` (PR 3) — append-only CRC32 intent journal.
- `settings_store.hpp` & `secure_config.hpp` (PR 3) — schema-versioned JSON
  settings (shared internal `qcore-json` target) with backup rotation +
  DPAPI-protected secret fields.
- `cache.hpp` (PR 3) — SHA-256 verified cache entries, LRU quota, one-day
  granularity `last_access`.
- `database.hpp` (PR 4) — SQLite wrapper verifying `WAL`, `synchronous=FULL`,
  `foreign_keys=ON`, `busy_timeout=5000`, RAII transactions, prepared
  statements only, transactional `user_version` migrations with pre-backup and
  fail-closed downgrade rejection, plus DPAPI-protected persistent rollback
  counter / revocation timestamp store.

Dependency direction: `qcore-storage` → `qcore-security` → `qcore-logging` →
`qcore-base`. `qcore-ipc` and `qcore-host` consume `qcore-security`.

---

## 3. Dependencies (`vcpkg.json`)

- **PR 1:** zero new vcpkg dependencies (Windows system library `Advapi32`
  only).
- **PR 2:** `libsodium` (D1 — Ed25519), plus Windows system libraries
  `bcrypt`, `crypt32`, `wintrust`.
- **PR 3:** zero new vcpkg dependencies; shared internal `qcore-json` static
  library extracted from `qcore-host`.
- **PR 4:** `sqlite3` (D6 — core features only, no FTS5/RTREE in v1).

---

## 4. Sequential PR plan

| PR | Branch | Scope | Status |
|---|---|---|---|
| PR 1 | `phase05/pr1-hardening` | Threat model, `qcore-security` process hardening, `/DEPENDENTLOADFLAG`, DACLs, no-reparse + handle canonical path, `ipc_identity` + constant-time token compare | **Merged (PR #15)** |
| PR 2 | `phase05/pr2-crypto` | `secret_buffer`, SHA-256, DPAPI envelope, Credential Manager, Ed25519 + rollback guard, Authenticode, `.dmp` secret-leak canary | **Merged (PR #16, main run #84 7/7, 506/506)** |
| PR 3 | `phase05/pr3-storage` | `qcore-json` shared target, `qcore-storage` atomic file + `io_backend` seam, `instance_lock`, `recovery_journal`, `settings_store` (incl. DPAPI secret fields), `cache` | **Merged (PR #17, main run #95 7/7, 573/573)** |
| PR 4 | `phase05/pr4-sqlite` | SQLite wrapper, transactional migrations + pre-backup + fail-closed downgrade, persistent rollback/revocation store, Phase 05 close-out | **Merged (PR #21, main run #119 7/7, 594/594) — closed the phase** |

---

## 5. Mandatory test matrix

| Required test | Lands in |
|---|---|
| Permission denied (restricted DACL read-back); symlink/junction/`../`/8.3 rejection | PR 1 |
| Pipe client wrong-SID (seam), unreadable-token, PID mismatch | PR 1 |
| DPAPI decrypt failure (corrupt envelope, wrong entropy, truncated) | PR 2 |
| Invalid signatures, wrong domain, Ed25519 rollback ordering, WinVerifyTrust mismatch & stale revocation | PR 2 |
| Secret-leak regression (logs, breadcrumbs, JSON crash report, and real `.dmp` scan) | PR 2 |
| Corrupt settings recovery from backup/journal; deterministic I/O fault injection | PR 3 |
| SQLite corruption; fail-closed on newer schema; transactional migration rollback | PR 4 |
| Arabic paths end-to-end (DACL/open, settings, atomic write, backup, SQLite UTF-16↔UTF-8) | PR 1, 3, 4 |

---

## 6. Locked decisions (D1–D8)

- **D1 — Ed25519 provider:** `libsodium` via vcpkg (deterministic across all
  supported Windows versions; avoids unverified CNG Ed25519 OS-version drift).
- **D2 — Revocation offline policy:** cache-only check; pinned + valid cert
  accepted offline up to **30 days** since the last successful revocation
  check, then **fail-closed** (revisited when the updater is built).
- **D3 — Single-instance lock:** `LockFileEx` exclusive non-blocking lock on a
  lock file in the data directory (OS releases automatically on crash; avoids
  abandoned-mutex semantics).
- **D4 — `secret_buffer` page locking:** no `VirtualLock` in v1 (avoids
  working-set quota failures); heap backing + `SecureZeroMemory` + `.dmp`
  canary scan.
- **D5 — Settings at rest:** plaintext JSON inside a DACL-protected directory
  for non-secret settings; secret-typed fields stored exclusively as DPAPI
  envelopes.
- **D6 — SQLite features:** core features only in v1 (no FTS5/RTREE).
- **D7 — Rollback counter storage:** independent DPAPI-protected file written
  atomically in the data directory (decouples signature checks from database
  availability).
- **D8 — Phase numbering:** Phase 05 = Security & Storage; the parked host
  integration draft renumbers to **Phase 06**.
- **D9 — Single-signer Authenticode pin (D-41/D-47):** verification requires
  **every** signer in the binary — nested signatures included — to be
  error-free and to match the one pinned publisher thumbprint. A
  legitimately **dual-signed** binary (a second signer under a different
  leaf certificate) is therefore **rejected by design**
  (`kSecurityThumbprintMismatch`, and the error message names the
  single-signer pin). Why: checking only the primary signer would let an
  appended attacker signature ride along unexamined — appending a nested
  signature does not invalidate the primary one (SEC-10). Integrators must
  ship binaries signed with exactly the pinned publisher leaf; timestamp
  countersigners are exempt from the pin (their chains must still be
  error-free) because their leaf is the timestamp authority, never the
  publisher. Supporting dual-signed binaries would need a multi-pin
  redesign of this decision, not a configuration flag.

---

## 7. Explicit non-goals for Phase 05

- No updater implementation (verification primitives only).
- No network code, TLS, or telemetry.
- No protection claim against same-user malware (A2) beyond exposure
  minimization and signed-payload verification.
- No wire-format changes to Phase 04 IPC or Phase 03 host bridge v1.

---

## 8. Instinct GO amendments (2026-12-03) — binding for PR 1–4

1. **Import-table DLL hardening (PR 1):** apply `/DEPENDENTLOADFLAG` to every
   shipped `.exe` so the OS loader restricts import resolution before entry
   (`wWinMain`/`wmain`/`main`); `harden_dll_loading()` remains the first
   statement of every entry point for subsequent `LoadLibrary` calls.
   *(ASan note: skipped under `QASSIMZ_ENABLE_ASAN` because MSVC's dynamic
   ASan runtime DLL lives on PATH in the VS toolset, not in System32 or the
   app output dir.)*
2. **Side-by-side DLL verification (PR 1):** verified directly from the tree:
   - `qassimz-ipc-worker` and `qcore-crash-test` ship **no** side-by-side
     DLLs → `/DEPENDENTLOADFLAG:0x800` (`LOAD_LIBRARY_SEARCH_SYSTEM32`) and
     `dll_search_scope::system32_only`.
   - `qassimz-host` ships **`WebView2Loader.dll`** beside `qassimz-host.exe`
     (`apps/qassimz-host/CMakeLists.txt` post-build copy; imported directly by
     `engine/qcore-host/src/webview.cpp`) → `/DEPENDENTLOADFLAG:0xA00`
     (`LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_APPLICATION_DIR`)
     and `dll_search_scope::system32_and_application_dir`. **Installer
     requirement:** the `qassimz-host` installation directory MUST NOT be
     writable by unprivileged users.
3. **Handle-based canonical path check (PR 1):** resolve canonical paths via
   `GetFinalPathNameByHandleW` on the open handle (never from the unverified
   path string) — defeats 8.3 short names, alternate volume paths, and
   parent-directory junctions.
4. **Crash-dump secret scan (PR 2):** `MiniDumpNormal` excludes heap but
   retains thread stacks; the secret-leak canary test scans the real `.dmp`
   file itself; if any secret trace appears, add a `MiniDumpCallback` filter
   or record an explicit evidence-backed decision.
5. **Rollback guard ordering (PR 2/4):** persist `highest_seen` **before**
   applying or using the verified payload so a mid-apply crash cannot reopen
   replay.
6. **Wrong-SID test shape (PR 1):** test `decide_pipe_client` exhaustively via
   synthetic inputs (CI runners have no second Windows account); integration
   tests cover PID mismatch and unreadable-token failure paths.

Standing organizational pins:
- `ipc_identity` lives in `qcore-security`; `qcore-ipc` calls it.
- Cache `last_access` is persisted at one-day granularity (no disk write per
  `get`).
- JSON parser extracted to a shared internal target (`qcore-json`) in PR 3.
- `SecureZeroMemory` on OS buffers before `LocalFree`/`CredFree`.
- `WinVerifyTrust` tested against a signed Windows system binary (no Root CA
  assumption on CI runners).
- Ed25519 production keys: the owner's offline key ceremony completed
  2026-12-04 and the production signing key is pinned in the accepted-key
  list (`kProductionPinnedPublicKeys`), with a separate offline revocation
  key pinned alongside it (PR #37; Issue #25 closed). Test keypair remains
  isolated under `QASSIMZ_TESTING` and is never accepted by production
  `verify_pinned`. `kSecurityNotConfigured` now applies only if every
  accepted slot were zero again.

---

## 9. Phase 05 close-out

Phase 05 closed when PR #21 merged on 2026-12-03 (main run #119
green: `clang-tidy mode=full count=0`, `/analyze` zero warnings,
crash-test PASS). Current main runs the 9-job workflow (9/9 green
on the latest close-out merges). Two items that were open at close
have since completed on main: the SEC-05 key ceremony with pinned
production keys (PR #37; Issue #25 closed) and the second-user
DPAPI check (Issue #26 closed).

Known open gaps, recorded as open. Two of the bullets below are
covered since Phase 05 closed — **DLL with special imports** by
Phase 06 Step 4.3b and **Subfolders inside the app dir** by
`security-appdir-dll-load-subdir-negative`; the rest stay open:

- **Non-admin smoke on the owner's machine — partially done**: the
  second-standard-user DPAPI check (another user's envelope fails
  closed, DPAPI error 2005, with user B's own plain smoke as the
  control) was run on the owner's PC on 2026-12-05 and recorded in
  Issue #26. That run did not exercise the real Defender lock:
  steps 1 and 2 of `docs/DEFENDER_SMOKE_PLAN.md` (20 settings saves,
  then again with a large file copy running) were not run as that
  plan defines them, and the manual steps remain open (GAP-02).
  Plainly: Credential Manager and the app-dir DLL probe under a
  non-admin account were also **not** covered by that check; they are
  covered on hosted CI instead, where the standard-user suites run
  under a throwaway local standard account with a loaded profile
  (Phase 06 Step 4 items 4.1/4.2).
- **Self-hosted runner**: no plan file exists in `docs/`; the intended
  design is the "Self-hosted nightly" section of
  `docs/DEFENDER_SMOKE_PLAN.md`. It would cover the real Defender
  lock only. Real `sleep_ms` timing and the standard-user suites
  (4.1/4.2) are closed on hosted CI. The real Defender lock on
  `MoveFileExW` has NOT been exercised yet; it stays GAP-02.
- **Real `sleep_ms` timing**: covered by two wall-clock tests on the
  production backend (Phase 06 Step 4.4):
  `ProductionBackendSleepWaitsAtLeastTheRequest` and
  `AtomicReplaceRetrySleepsRealTimeUnderARealLock`. Lower bounds
  only — precision/accuracy claims stay out, and the real Defender
  lock stays GAP-02. (Phase 06 Step 4.5a additionally asserts the
  rollback lock-retry sequence through an injectable backend.)
- **DLL with special imports**: covered by Phase 06 Step 4.3b —
  `security-appdir-dll-load-delayload` and its negative control
  `security-appdir-dll-load-delayload-negative` load a DLL carrying
  a delay-loaded USER32 import and a forwarded export under the
  hardened search order.
- **Subfolders inside the app dir**: covered by
  `security-appdir-dll-load-subdir-negative` — `APPLICATION_DIR`
  is the executable directory only; subdirectories are not
  searched (see `docs/THREAT_MODEL.md` § DLL search order).
- **Host does not use `qcore-storage` yet**: wiring storage into the host
  is Phase 06; storage startup failures must surface to the user there,
  never continue with recovery silently skipped.
- **SEC-05 runtime revocation pieces (deferred follow-ups, kept open
  on purpose)**: the ceremony is done and the keys are pinned, but
  three runtime pieces are not implemented and stay tracked as open
  Issues — **#33** wire `verify_revocation_payload` into the runtime
  update flow, **#34** runtime key rejection without a new build,
  **#35** enforce the 30-day offline revocation-check cap (D2).
  This phase does not close them.
