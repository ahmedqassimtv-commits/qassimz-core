# Defender / non-admin smoke plan (GAP-02)

Status: **Deferred** — tracked in GitHub Issue #26; this file is the record.

## Why this exists

Two behaviors cannot be proven on hosted CI runners:

1. **Real Defender locking.** `atomic_file` retries `replace`
   against sharing violations with a bounded budget (10 attempts,
   25 ms ×2 backoff capped at 200 ms). Hosted runners run Defender
   with exclusions/timing that do not reproduce a real
   on-access scan holding the destination file. The retry logic
   is unit-tested against `io_backend_fake`
   (`engine/qcore-storage/tests/io_backend_fake.hpp`); the real
   lock is not.
2. **Non-admin DPAPI / credential behavior.** DPAPI CurrentUser
   envelopes and the credential store behave differently under
   a non-admin, non-elevated token. Hosted runners run as admin.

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
   (`kSecurityDpapiFailed` / user-mismatch), never silently
   reinitialize. With the smoke binary:
   - As user A: `qassimz-smoke --protect-file C:\Users\Public\envelope.qsec`
   - As user B (standard, non-admin): `qassimz-smoke --unprotect-file C:\Users\Public\envelope.qsec`
   - Correct: prints `BLOCKED` (exit 3). Failure: prints
     `UNPROTECTED OK`. User B should also run the plain smoke
     once (own envelope must pass) so the refusal is isolation,
     not a broken DPAPI.

Record date, Windows build, Defender engine version, and
pass/fail per step in the Issue.

## Self-hosted nightly (long-term)

Per `docs/` self-hosted runner plan (separate smoke workflow,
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
- Not proven: real Defender lock timing, real non-admin token
  behavior. Those stay **UNCOVERED** until the manual smoke or
  the self-hosted nightly runs.
