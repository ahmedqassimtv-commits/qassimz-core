# Phase 05 — SECURITY & STORAGE

Status: **PR 4 (PR #21) closes Phase 05 upon merge; PR 1–PR 3 merged**.
The phase is complete when PR #21 merges. Design + threat model approved in full by
Instinct (2026-12-03) with six binding amendments (§8) and owner-locked
decisions D1–D8 (§6). Closed baseline: `v0.2.1` on `main`
(`bbd85f496786555668f26bcb3c4d1391941525c5`, CI run #78 7/7 green, tag
`v0.2.1`).

Quality gates are non-negotiable for every PR in this phase: MSVC `/analyze`
zero warnings, `clang-tidy mode=full count=0` with zero `NOLINT`, ASan green,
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
  (`"QASSIMZ/<type>/v1\0"`), fail-closed unconfigured production key sentinel
  until offline key ceremony, test key isolated under `QASSIMZ_TESTING`, and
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
| PR 4 | `phase05/pr4-sqlite` | SQLite wrapper, transactional migrations + pre-backup + fail-closed downgrade, persistent rollback/revocation store, Phase 05 close-out | **Closes the phase on merge (PR #21)** |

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
- Ed25519 production pinned key stays fail-closed (`kSecurityNotConfigured`)
  until the owner's offline key ceremony; test keypair is isolated under
  `QASSIMZ_TESTING` and never accepted by production `verify_pinned`.

---

## 9. Phase 05 close-out

Phase 05 closes when PR #21 merges: PRs #15–#20 are merged, and PR #21
is the closing PR, gated on a 7/7 green CI run (`clang-tidy
mode=full count=0`, `/analyze` zero warnings, crash-test PASS) before
merge.

Known open gaps, recorded as open — none of these is closed by this
phase:

- **Non-admin smoke on the owner's machine**: DPAPI envelope round-trip,
  Credential Manager, and the app-dir DLL probe have executed only on CI
  runners; a run under the owner's non-admin account on his own PC is
  still outstanding.
- **Self-hosted runner**: the plan exists
  (`qassimz-self-hosted-runner-plan.md`); until it runs, the real
  Defender lock on `MoveFileExW` and real `sleep_ms` timing remain
  declared coverage gaps, not CI claims.
- **Real `sleep_ms` timing**: retry backoff timing is verified by attempt
  counts and fake-clock sums only; wall-clock timing on a real machine
  is unverified.
- **DLL with special imports**: the 0xA00 side-by-side probe covers a
  plain DLL; a DLL with delay-load or forwarded imports is untested.
- **Subfolders inside the app dir**: the side-by-side check covers DLLs
  beside the exe; DLLs in subfolders of the application directory are
  not covered by the probe.
- **Host does not use `qcore-storage` yet**: wiring storage into the host
  is Phase 06; storage startup failures must surface to the user there,
  never continue with recovery silently skipped.
- **Production Ed25519 signing key ceremony (`SEC-05`, deferred):**
  `kProductionPinnedPublicKey` in `engine/qcore-security/src/signature.cpp`
  remains all-zero (fail-closed -> `kSecurityNotConfigured`) until the owner
  completes the offline key ceremony and wires the updater consumer in Phase 06.
