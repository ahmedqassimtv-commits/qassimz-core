# QASSIMZ Core

Native C++20 desktop platform for the QASSIMZ software system: a shared
engine (Guardian, isolated workers, secure updates) plus a Win32 + WebView2
host that reuses the existing React/TypeScript interfaces.

> Phases 01–05 are closed (Phase 05: Security & Storage, closed
> 2026-12-03; production signing keys pinned 2026-12-04). The
> full audit this work is based on is `docs/QASSIMZ_MASTER_AUDIT.md`.

## Current state

- Build infrastructure: CMake + Ninja + vcpkg Manifest Mode (pinned
  baseline), CMake presets; GitHub Actions on `windows-latest`
  and `ubuntu-latest` (see CI below).
- Engine libraries: `qcore-base` (version/build info, error/result
  model), `qcore-logging`, `qcore-diagnostics` (crash dumps),
  `qcore-json` (strict JSON parser), `qcore-host` (Win32 + WebView2
  host, bridge protocol v1), `qcore-ipc` (versioned IPC protocol,
  Named Pipes transport, Job Object process isolation),
  `qcore-security` (DLL hardening, Authenticode/Ed25519, DPAPI,
  credential store, IPC identity), `qcore-storage` (atomic files,
  SQLite database, settings, rollback store, instance lock).
  Apps: `qassimz-host`, `qassimz-ipc-worker`, plus
  `qassimz-smoke` (manual verification binary, not shipped).
- Phase status: Phases 01–05 are closed. Phase 04 delivered IPC &
  process isolation; Phase 05 delivered Security & Storage —
  process/DLL hardening, DPAPI envelopes, Ed25519 verification
  with rollback protection, atomic storage, and SQLite with
  transactional migrations. The production Ed25519 signing and
  revocation public keys are pinned (offline key ceremony
  completed 2026-12-04), and real-machine verification under
  standard Windows users (Defender-lock atomic writes, DPAPI
  cross-user fail-closed) is done. Main CI is green (9/9 jobs).
  The v0.2.1 amendment waves (`docs/V0_2_1.md`) are complete and
  merged; project version is 0.2.1. Phase 06 Steps 1–4 are
  complete, with 4.1, 4.2 and 4.4 declared as gaps:
  the host opens its storage at startup (unrecoverable storage
  failures stop startup with a visible error, recoverable ones
  run in a visible degraded mode), launches and supervises
  the IPC worker process (job-object containment incl. a one-process limit, verified
  handshake, bounded restart; a worker failure degrades visibly
  instead of taking the host down), and verifies the worker
  binary before every launch (Authenticode with a pinned signer
  thumbprint, signed manifest through the pinned Ed25519 keys
  and the persistent rollback guard; until a signing
  certificate exists the worker fails closed, visibly).

## Prerequisites (Windows)

- Visual Studio 2022 or newer with the MSVC C++ workload (default toolset; no toolset
  version is pinned — CMake picks the installed default).
- CMake 3.28+ and Ninja (both preinstalled on `windows-latest` runners).
- vcpkg as a Git submodule in `third_party/vcpkg`, pinned to the same
  commit as `builtin-baseline` in `vcpkg.json`
  (`ba33ef1a2fb3c6519e819cd767bb8fd1677f1323`). Nothing depends on the
  runner's preinstalled `C:\vcpkg` anymore. After cloning, fetch it with
  `git submodule update --init --depth 1`, then build once with
  `third_party/vcpkg/bootstrap-vcpkg.bat` (the CI does the same, with the
  built `vcpkg.exe` cached between runs).

## Build

```powershell
cmake --preset windows-msvc-debug
cmake --build --preset windows-msvc-debug
ctest --preset windows-msvc-debug --output-on-failure
```

Presets: `windows-msvc-debug`, `windows-msvc-release`,
`windows-msvc-asan` (RelWithDebInfo + AddressSanitizer),
`windows-msvc-release-cxx23` (configure + build only),
`windows-msvc-analyze` (`/analyze`), `windows-msvc-clang-tidy`.

## CI

GitHub Actions: on `windows-latest`, build + test
(Debug / Release / ASan / C++23 — all four run the test suite),
`static-analysis (clang-tidy)`, `static-analysis (MSVC
/analyze)`, and `crash-test` (verifies a real, analysable
crash dump tied to the build); on `ubuntu-latest`,
build + test of the portable units (GCC Debug and
ASan+UBSan). Every test job enforces the GTEST_SKIP
allow-list gate (empty by default), and the Release job
verifies CFG/CET markers in the shipped executables.

The clang-tidy job runs in one of three modes (full / changed
/ skip): full on pushes to `main` and whenever a fallback
trigger is present (headers, build files, `.github/**`, …);
changed analyses only the C++ files a PR touches; skip
succeeds quickly when no C++ changed. The locked design and
evidence record live in `docs/CI_GUARDRAILS.md` §7.

## Rules

- No push, release, tag, or merge without the owner's explicit approval.
- Python apps in `qassimz-monorepo` stay untouched until replacements are
  proven and the migration phase starts.

## License

Proprietary. All rights reserved. No license is granted for use, copying or distribution of this code.
