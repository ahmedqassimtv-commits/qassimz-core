# QASSIMZ Core

The native C++20 foundation under the QASSIMZ desktop applications: a hardened Win32 host that
renders the interface in a locked-down WebView2, an isolated worker process that does the heavy
work, the IPC between them, the security primitives that make the isolation mean something, and
durable storage underneath.

![QASSIMZ Core engine architecture: ten libraries in seven dependency bands, three apps on top, and the parts that do not exist yet](docs/engine-map.png)

**Version 0.3.0** · tree at `main` · **1119** tests on Linux, **1531** on Windows, every count pinned in
`.github/scripts/expected_counts.json` · **17** CI jobs plus the engine-register gate.

## What this repository is

Nineteen static libraries, four executables and one Python package. It is not an application: it is the
part every QASSIMZ application will share. The honest summary is in [What does not exist](#what-does-not-exist).

| Path | What lives there |
|---|---|
| `engine/` | Eighteen libraries, in dependency order below. |
| `apps/` | `fontdraft` (FontDraft, the fonts app), `qassimz-host` (the shipping Windows app), `qassimz-ipc-worker` (the isolated worker), `qassimz-smoke` (manual verification binary, not shipped). |
| `packages/qassimz_qdt` | Python reference implementation of the QDT document container, with a 14-file hostile corpus. Not part of the CMake build. |
| `docs/` | 37 documents: API reference, change register, CI guardrails, phase plans, threat model, standing rules. |
| `experiments/` | Exploratory work, deliberately outside every gate. |
| `tools/local_gate.py` | Local mirror of the CI matrix, run before a push. |

## The module map

Dependencies point one way, upwards. A library may use anything below it and nothing above it.

| Band | Module | What it is for | Public headers | Tests |
|---|---|---|---|---|
| 06 | `qassimz-host` | The shipping application: window, bridge handlers, single-instance handoff, document open, crash notice. Windows only. | — | 56 cases, 11 suites |
| 06 | `qassimz-ipc-worker` | The isolated process. Answers `worker.ping`, `worker.shutdown` and `image.open_document`. Windows only. | — | 13 cases, 4 suites |
| 06 | `qassimz-smoke` | Manual GAP-02 verification binary. Built, never shipped, never run by CI. | — | none |
| 06 | `fontdraft` | FontDraft, the fonts app: the Win32 and WebView2 host for the font panel, with index fetch, store and activation. Windows only. | — | 22 cases, 3 suites |
| 05 | `qcore-host` | Win32 window, locked-down WebView2, bridge protocol, lifecycle and recovery machines, storage runtime, worker supervisor. Windows only. | 11 | 378 cases, 67 suites |
| 05 | `qcore-plugin` | The plugin boundary: one ABI, a registry, a loader, two built-in adapters and a sample plugin. | 7 | 59 cases, 7 suites |
| 04 | `qcore-image` | Layered document model, ten image formats, pixel formats, ICC reader, colour transform. | 15 | 122 cases, 19 suites |
| 04 | `qcore-color` | Linear-light colour grading, presets and still-image encode. | 5 | 20 cases, 4 suites |
| 04 | `qcore-doc` | The undoable command stack: push, merge, macros, clean state, undo limit. | 5 | 58 cases, 3 suites |
| 04 | `qcore-media` | The time base and a validated frame descriptor. | 3 | 27 cases, 2 suites |
| 04 | `qcore-audio` | The audio engine: sample formats, channel layouts, buffer and block descriptors, the f32 mix bus and the metering path. | 6 | 50 cases, 4 suites |
| 04 | `qcore-video` | The video engine: the owning frame over the media descriptor, the frame request/response pair, a bounded frame cache, the decode scheduler skeleton, the decoder backend seam with its explicit terminal state, the driver that joins the two, and the buffer pool a decoder takes its frames from. | 6 | 72 cases, 5 suites |
| 04 | `qcore-text` | The text engine: styles, glyphs, shaped runs and lines. Stage A carries the types and the empty-input shaping contract; no font is opened yet. | 5 | 26 cases, 6 suites |
| 04 | `qcore-project` | The typed property model: properties, keyframe tracks, objects and the two reference kinds over them. | 5 | 25 cases, 4 suites |
| 04 | `qcore-interchange` | Integer-tick timeline interchange and project readers/writers: XMEML, OTIO, FCPXML, EDL CMX 3600, .fcproj, .prproj. | 5 | 29 cases, 6 suites |
| 04 | `qcore-fonts` | The font library: index, store and activation. | 4 | 32 cases, 6 suites |
| 03 | `qcore-ipc` | Envelope, framing, channel state machine, router, Named Pipes transport, Job Objects. | 7 | 172 cases, 36 suites |
| 02 | `qcore-storage` | Atomic files, settings, SQLite with migrations, cache, instance lock, recovery journal, rollback guard. | 8 | 120 cases, 8 suites |
| 02 | `qcore-security` | DLL hardening, DPAPI, Credential Manager, Ed25519 with rollback protection, Authenticode, IPC peer identity. | 9 | 71 cases, 14 suites |
| 01 | `qcore-logging` | Rotating, redacting logger with breadcrumbs for the crash report; memory snapshots, plus a best-effort mirror file sink. | 2 | 35 cases, 2 suites |
| 01 | `qcore-json` | Strict JSON value, reader and writer. No arrays, depth capped at 32. | 1 | 23 cases, 2 suites |
| 01 | `qcore-diagnostics` | Crash handler, minidump plus JSON report, stack capture. Win32 backend. | 1 | 19 cases, 7 suites |
| 00 | `qcore-base` | Result and error model, config, version and build identity, RAII helpers, UTF-8 paths. | 9 | 83 cases, 12 suites |

Case counts are `TEST`/`TEST_F` declarations in the sources. The numbers CI enforces are larger,
because gtest expands typed and parameterised tests and six CTest entries are not gtest cases at
all: see [Tests](#tests).

Dependency direction, in the form the headers use:
`base <- logging <- diagnostics`, `base <- json`, `base <- security <- storage`,
`base/logging/security <- ipc`, `base/logging <- image`, `base/logging <- doc`, everything `<- host`.

## What the engine does today

- **A hardened host.** One Win32 window, one locked-down WebView2, a strict JSON bridge (64 KiB
  messages, origin restricted to `https://app.qassimz.local`, exact-match type allowlist). DLL
  loading is hardened first thing in `main`; the data directory is created with a current-user-only
  DACL.
- **Isolation that is verified, not assumed.** The worker runs inside a Job Object with a
  one-process limit, handshakes with a per-launch session token delivered through the environment,
  proves liveness, and restarts with bounded backoff. Its binary is verified before every launch by a
  build-generated SHA-256 pin or by Authenticode against a pinned signer thumbprint.
- **Visible degradation instead of a silent crash.** Unrecoverable storage failures stop startup with
  a readable error; recoverable ones run in a degraded mode that the interface shows. A third
  renderer failure inside 60 seconds shows the fallback page; a browser-process failure exits with
  code 4.
- **Durable storage.** Atomic replace with a sharing-violation retry, single-instance lock, recovery
  journal with torn-tail detection, versioned settings with a `.bak` fallback, SQLite in WAL mode with
  `synchronous=FULL` and one transaction per migration step, quota-bounded SHA-256 cache.
- **Documents.** A layered document model with PNG, JPEG, PSD/PSB, TIFF, OpenRaster, Paint.NET,
  Krita, XCF, SVG and PDF readers, seven pixel formats, a portable ICC v2/v4 reader and a six-step
  colour transform whose identity case is bit-exact. An undoable command stack with macros, merging,
  clean state and a 10,000-step property test.
- **Opening a document end to end.** The interface asks `host.open_document`, the host forwards
  `image.open_document` to the worker, and the reply paints the layer tree without transferring a
  single pixel.

## What does not exist

Stated plainly, because the difference between the chassis and an editor is the whole point:

- **No playback.** No render graph, no compositor and no playback surface: `qcore-video` carries a bounded frame cache and the scheduler that orders a sequence, not a player, and nothing drives a presentation clock yet.
- **No video or audio pipeline.** The image module decodes still images only; there is no container parsing, no video codec, no audio codec, no decoder binding, no GPU surface and no audio device. `qcore-video` holds the frame, the request/response pair, the cache and the scheduler, and `qcore-audio` the mix bus and the meter; the decoders and the device are later stages.
- **No timeline.** No media clock, keyframes, transforms, masks or time remap.
- **No GPU path.** The colour transform is CPU float32.
- **No document save.** `qcore-doc` is the undo stack; the document model and save are the next step
  in its order.
- **No AAF or IMF.** The interchange module reads and writes XMEML, OTIO, EDL CMX 3600 and the
  native `.qdproj`, reads FCPXML 1.9-1.11 and FilmCraft `.fcproj`, and round-trips `.prproj`;
  AAF and IMF are not implemented.
- **No updater**, so runtime revocation delivery (Issues #33-35) is not implemented.
- **No out-of-tree consumption.** There are no `install()` or `export()` rules; the libraries are
  consumed inside this repository only.

## Build

Prerequisites: Visual Studio 2022 or newer with the MSVC C++ workload, CMake 3.28+, Ninja, and the
vcpkg submodule (`git submodule update --init --depth 1`, then
`third_party/vcpkg/bootstrap-vcpkg.bat` once). vcpkg runs in manifest mode against the baseline in
`vcpkg.json`; the submodule is pinned to the same commit.

```powershell
cmake --preset windows-msvc-debug
cmake --build --preset windows-msvc-debug
ctest --preset windows-msvc-debug --output-on-failure
```

Presets: `windows-msvc-debug`, `windows-msvc-release`, `windows-msvc-asan` (RelWithDebInfo plus
AddressSanitizer), `windows-msvc-release-cxx23`, `windows-msvc-analyze` (`/W4 /analyze`),
`windows-msvc-clang-tidy`, `windows-msvc-release-prod` (the shipped worker configuration, no test
surface), `linux-gcc-debug` and `linux-gcc-asan`.

The portable half — base, logging, json, the pure IPC layers, storage's POSIX backend, security's
portable crypto, image and doc — also builds and tests on Linux:

```bash
cmake --preset linux-gcc-debug && ctest --preset linux-gcc-debug
```

## Tests

| Report | Tests |
|---|---|
| `linux-gcc-debug`, `linux-gcc-asan` | 1119 each |
| `windows-msvc-debug`, `-release`, `-release-cxx23`, `-analyze` | 1531 each |
| `windows-msvc-asan` | 1529 |
| Portable suites pinned by name | 149 |

Windows ASan is two short by design: the diagnostics Arabic-path crash test and the security
secret-leak canary are both excluded under ASan, because its vectored exception handler intercepts
the deliberate access violation before the crash filter runs.

The counts are not documentation, they are a gate. `.github/scripts/expected_counts.json` pins the
number of tests every report must contain, so a run that gains or loses one test without that file
moving fails. A GTEST_SKIP allow-list, empty by default, permits no skips at all.

## CI

Seventeen jobs on GitHub Actions, plus `engine-register` as its own workflow:

| Job | What a green run proves |
|---|---|
| `build+test (windows-msvc-debug / release / asan / release-cxx23)` | Four Windows configurations build and run the full suite. Release also verifies CFG, CET and `/DEPENDENTLOADFLAG` in all three executables, and runs the standard-user suites under a throwaway local account. |
| `build+test-linux (linux-gcc-debug / asan)` | The portable half under GCC, plus the non-Windows tidy gate over the 7 translation units Windows never compiles, the suppression ratchet, and the QDT package tests. |
| `static-analysis (clang-tidy shard 0…5)` | Six shards over the Windows compilation database with a pinned LLVM 22.1.8 and warnings as errors. Full on `main`, changed files on a pull request, skipped when no C++ changed. |
| `static-analysis (clang-tidy coverage)` | The six shard counts sum to the database size, so no file escapes analysis silently. |
| `static-analysis (MSVC /analyze)` | `/W4` and `/analyze` with warnings as errors over every target including tests, then the suite runs on the analyzed build. |
| `crash-test (release, no ASan)` | A real access violation produces an analysable dump, a JSON report and a matching PDB, on the configuration that ships. |
| `production worker` | The shipped worker is built without test surface and carries no demo string, in ASCII or UTF-16. |
| `unsigned-worker override` | The development override is refused outside a single-config Debug build, and its true branch works where it is allowed. |
| `engine-register` | A change under `engine/` adds a REG entry to `docs/ENGINE_CHANGE_REGISTER.md` in the same pull request (a module's own `tests/` is exempt). |

Sixteen scripts under `.github/scripts/` gate the runs: the skip allow-list, the JUnit count gate, the
UI sync check, the test-seam gate over 19 `*_for_test` seams, three node render checks, the timeout
gates, the hardening checker, the suppression ratchet, the tidy coverage proof, the demo-string
rejection, the engine register check and the standard-user runner.

`python tools/local_gate.py` mirrors the matrix locally so a push can be checked before it costs a
run; `--full` adds the opt-in steps, `--linux` covers the portable half.

The local gate is not the whole gate: `local_gate.py` records the tidy shards as CI-only unless
local clang-tidy is exactly the pinned 22.1.8, so before a push run clang-tidy yourself over the
module's sources and tests with the project `.clang-tidy` and warnings as errors. CI enforces the
same check over the Windows compilation database, so a local pass is a required check rather than
a substitute for it, and the version drift in `docs/CI_GUARDRAILS.md` §12 says which findings
belong to the newer tool.

## Rules that govern a change

- **No push, tag, release or merge without the owner's explicit approval.** A green run is permission
  to ask, not permission to merge.
- **Tests ship with the change.** No later test pass, no "tests later" branch. Exploratory work lives
  in `experiments/`, is never built or counted, and nothing moves from there into the gated tree
  without a test.
- **Win32 code is unverified until Windows CI runs it.** A local Linux build never compiles a
  `_win32.cpp` file, so "passed locally" must name the platform, and every pull request declares
  whether its Win32 paths are executed on CI, partially covered through a seam, or not executed.
- **The dependency set is closed.** zlib is the one approved exception, for a specific order. Any
  other library is an owner decision with a licence review, a supply-chain review and an update
  policy in writing before the pull request that adds it.
- **No suppressions.** No `/wd`, no `#pragma warning(disable)`, no `NOLINT`, no `GTEST_SKIP`, no
  `DISABLED_`, no `#if 0`. One documented false positive is allowed through a single helper. The
  suppression ratchet fails the build if any count rises above its baseline.
- **Push once.** A newer push cancels the run in flight; report the run whose head is the current
  head of the branch.

The full record, each rule with the run that proves it, is in `docs/CI_GUARDRAILS.md` and
`docs/MUSE_STANDING_RULES.md`.

## Documentation

| Document | What it answers |
|---|---|
| [`docs/ENGINE_API.md`](docs/ENGINE_API.md) | What an app developer needs from each library, written from the headers. |
| [`docs/ENGINE_CHANGE_REGISTER.md`](docs/ENGINE_CHANGE_REGISTER.md) | Every change under `engine/`, REG-001 onwards, with constants, verification and revert steps. |
| [`docs/CI_GUARDRAILS.md`](docs/CI_GUARDRAILS.md) | Every gate, and the failure that created it. |
| [`docs/MUSE_STANDING_RULES.md`](docs/MUSE_STANDING_RULES.md) | Recurring mistakes, each with the run that proves it. |
| [`docs/ACCEPTED_OPEN_ITEMS.md`](docs/ACCEPTED_OPEN_ITEMS.md) | The four things the project knowingly closes without. |
| [`docs/THREAT_MODEL.md`](docs/THREAT_MODEL.md) | What the isolation defends against. |
| [`docs/PHASE_0*_*.md`](docs/) | The plan and closure record of each phase, 01 through 06. |

`docs/ENGINE_API.md` and `docs/ENGINE_CHANGE_REGISTER.md` are the in-tree sources of truth for the
surface and the history; the architecture document produced alongside this README is a reading of
them plus the tree, and is not committed here.

## License

Proprietary. All rights reserved. No license is granted for use, copying or distribution of this code.
