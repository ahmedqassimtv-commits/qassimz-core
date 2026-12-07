# Defender / non-admin smoke plan (GAP-02)

Status: **Second-user DPAPI check performed 2026-12-05** — user A (`adred`, standard user) protected an envelope; user B (second standard account on the same machine) was refused with `BLOCKED` (error 2005, kSecurityAccessDenied), and user B's own plain smoke passed as the control. Recorded on GitHub Issue #26, closed 2026-12-05; this file is the record. The Defender-lock steps (1–2) and the self-hosted nightly remain open.

## Why this exists

One behavior cannot be proven on hosted CI runners:

1. **Real Defender locking.** `atomic_file` retries `replace`
   against sharing violations with a bounded budget (10 attempts,
   25 ms ×2 backoff capped at 200 ms). Hosted runners run Defender
   with exclusions/timing that do not reproduce a real
   on-access scan holding the destination file. The retry logic
   is unit-tested against `io_backend_fake`
   (`engine/qcore-storage/tests/io_backend_fake.hpp`); the real
   lock is not.
2. **Non-admin DPAPI / credential behavior.** Now proven on hosted
   CI: the standard-user suites run under a throwaway local
   standard account with a loaded profile (Phase 06 Step 4 items
   4.1/4.2). What that run proves is a fresh standard profile —
   profile load, vault creation, first-logon DPAPI master key;
   the credential store itself is per-user
   (`CRED_PERSIST_LOCAL_MACHINE`), not per-privilege. This plan's
   remaining manual scope is item 1, the real Defender lock.

## Manual smoke (release checklist)

Run on a real Windows machine, standard (non-admin) user,
Defender real-time protection ON, no exclusions for the app
folder:

1. Install/run the host; perform 20 settings saves in a row
   (each save replaces the settings file atomically). All must
   succeed; no save may surface a sharing-violation error.
2. With a large file copy running in the background (Defender
   busy), repeat step 1. Same expectation.
3. Sign in (DPAPI envelope write + credential store write),
   restart the app, confirm the secret reads back.
4. Repeat step 3 as a second standard user on the same machine;
   the first user's envelope must fail closed
   (`kSecurityAccessDenied` (2005) — a wrong-user envelope
   surfaces as access-denied, which is what the recorded run
   printed; `kSecurityDpapiFailed` (2011) is the
   corrupt-or-tampered branch, not user mismatch), never
   silently reinitialize. With the smoke binary:
   - As user A: `qassimz-smoke --protect-file C:\Users\Public\envelope.qsec`
   - As user B (standard, non-admin): `qassimz-smoke --unprotect-file C:\Users\Public\envelope.qsec`
   - Correct: prints `BLOCKED` (exit 3). Failure: prints
     `UNPROTECTED OK`. User B should also run the plain smoke
     once (own envelope must pass) so the refusal is isolation,
     not a broken DPAPI.

Record date, Windows build, Defender engine version, and
pass/fail per step in the Issue.

## Self-hosted nightly (long-term)

As designed here (no separate runner plan file exists; separate smoke workflow,
never on the merge path):

- Nightly job on the self-hosted runner executes steps 1–3
  above via a scripted smoke binary.
- Flake policy: 5 iterations of the replace-under-lock case;
  the nightly fails only if ≥2 iterations fail.
- A hosted-runner heartbeat workflow fails if the last
  successful self-hosted run is >26 h old, so a dead runner is
  loud, not silent.

## What CI proves today (and what it does not)

- Proven: retry budget, backoff floors, error classification,
  and fail-closed behavior against the fake backend; DPAPI
  error classification against synthetic codes.
- Not proven: real Defender lock timing. Real non-admin DPAPI
  isolation **was** proven by the manual second-user run on
  2026-12-05: user B's unprotect of user A's envelope printed
  `BLOCKED` with error 2005 (kSecurityAccessDenied), and user
  B's own plain smoke passed (control), so the refusal is
  isolation, not a broken DPAPI. Recorded on Issue #26
  (closed 2026-12-05). Of this plan's record fields, the date
  and the per-step results were captured; the Windows build
  and the Defender engine version were not recorded. The
  Defender-lock steps (1–2) stay **UNCOVERED** until they are
  run or the self-hosted nightly exists.

The smoke binary exercises the DPAPI primitive directly
(protect/unprotect of an envelope file). The host identity
path in `engine/qcore-host/src/storage_runtime.cpp` (around
504–532), which refuses to regenerate the identity secret
after a DPAPI or envelope failure, is a separate path this
smoke does not exercise.
