# QASSIMZ Core

Native C++20 desktop platform for the QASSIMZ software system: a shared
engine (Guardian, isolated workers, secure updates) plus a Win32 + WebView2
host that reuses the existing React/TypeScript interfaces.

> Phases 01–03 are closed; Phase 04 (IPC & process isolation) is in
> closeout. The full audit this work is based on is
> `docs/QASSIMZ_MASTER_AUDIT.md`.

## Current state

- Build infrastructure: CMake + Ninja + vcpkg Manifest Mode (pinned
  baseline), CMake presets; GitHub Actions on `windows-latest` (7 jobs —
  see CI below).
- Engine libraries: `qcore-base` (version/build info, error/result
  model), `qcore-logging`, `qcore-diagnostics` (crash dumps),
  `qcore-host` (Win32 + WebView2 host, bridge protocol v1), `qcore-ipc`
  (versioned IPC protocol, Named Pipes transport, Job Object process
  isolation). Apps: `qassimz-host`, `qassimz-ipc-worker`.
- Phase status: Phases 01–03 are closed. Phase 04 (IPC & process
  isolation) — protocol, transport, worker and CI hardening are merged;
  closeout is in progress. Next, in order: the v0.2.1 amendment waves
  (`docs/V0_2_1.md`), then Phase 05 — host integration (wiring the IPC
  transport and worker into `qcore-host`).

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

GitHub Actions on `windows-latest`, 7 jobs: build + test
(Debug / Release / ASan, plus a C++23 build-only check),
`static-analysis (clang-tidy)`, `static-analysis (MSVC
/analyze)`, and `crash-test` (verifies a real, analysable
crash dump tied to the build).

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
