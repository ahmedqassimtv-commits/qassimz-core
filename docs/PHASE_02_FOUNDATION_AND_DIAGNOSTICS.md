# Phase 02 — Foundation & Diagnostics (preparation record)

**Status: COMPLETE — Phase 02 closed 2026-11-29 on CI run #18 (all 6 jobs green, commit `3ddb1de`; see §6.2). Awaiting the owner's review and formal approval before any Phase 03 step.**
**Scope note (owner's order): Phase 02 = spec Phase 2 (diagnostics) + the foundation items pulled forward from spec Phase 3 (qcore-base error/result/config/resource + qcore-logging). The full platform, memory and concurrency layers that remain in spec Phase 3 are out of scope here.**

Basis: MASTER SPEC V2.1 + Phase 00 audit (`docs/QASSIMZ_MASTER_AUDIT.md`) + Phase 01 record (`docs/PHASE_01_BUILD_INFRASTRUCTURE.md`, closed 2026-11-29, commit `2496a56b`). Baseline carried forward from Phase 01: C++20; MSVC primary (`/W4 /permissive- /EHsc /Zc:__cplusplus`); clang-tidy 22.1.8 strict (`WarningsAsErrors: '*'`); vcpkg baseline `ba33ef1a2fb3c6519e819cd767bb8fd1677f1323`; gtest 1.18.0.

## 1. Files changed

### 1.1 Frozen public contracts (read by QA 2026-11-29; NOT rewritten by QA)

| File | Stream | What it is |
|---|---|---|
| `engine/qcore-base/include/qcore/error.hpp` | Stream 1 | `qcore::error` value + `qcore::errors::*` codes (`kOk` 0 … `kInternal` 5) + `make_error` |
| `engine/qcore-base/include/qcore/result.hpp` | Stream 1 | `qcore::result<T, E>` + `result<void, E>` (`ok`/`err`, `and_then`, `transform`, `or_else`, `value_or`); no exceptions |
| `engine/qcore-base/include/qcore/config.hpp` | Stream 1 | Typed key/value config: `load_file`, `from_string`, `get_string`/`get_int`/`get_bool`/`get_double`, `set` overloads, `load_environment`, `contains`, `keys()` (sorted) |
| `engine/qcore-base/include/qcore/resource.hpp` | Stream 1 | `scope_exit` / `scope_guard`, `unique_resource`, Windows-only `unique_handle` (empty value `INVALID_HANDLE_VALUE`) |
| `engine/qcore-logging/include/qcore/logging.hpp` | Stream 2 | Structured async redacting logger: levels trace…fatal, ring-buffer breadcrumbs, bounded 1024-record file queue, rotation, fail-closed redaction, global `instance()` |
| `engine/qcore-diagnostics/include/qcore/diagnostics.hpp` | Stream 3 | Crash capture + reporting: `crash_backend` interface, `wer_crash_backend`, `install/uninstall_crash_handler`, `capture_stack_trace`, `write_crash_report`, `test::deliberate_null_crash` |
| `engine/qcore-diagnostics/include/qcore/memory_monitor.hpp` | Stream 3 → Stream 2 (MOVED 2026-11-29, see §1.3) | `memory_snapshot` + `current_process_memory()`; include path `qcore/memory_monitor.hpp` does NOT change |

### 1.2 Implementations + tests + harness (engineers delivering; QA read-only in Phase 1)

| File | Stream | Status as read 2026-11-29 |
|---|---|---|
| `engine/qcore-base/src/error.cpp`, `config.cpp` (+ Phase 01 `version.cpp`, `build_info.cpp`) | Stream 1 | Present; `config.cpp` (297 lines) uses `qcore::errors::*` correctly |
| `engine/qcore-base/tests/test_qcore_base.cpp` | Stream 1 (Phase 01) | Present: **7** `TEST(` cases (`Version` 3 + `BuildInfo` 4) — read from the file in the closing edit 2026-11-29; the skeleton missed this file. Pass count is from CI run #18 (93/93 incl. these 7) |
| `engine/qcore-base/tests/test_qcore_foundation.cpp` | Stream 1 / QA (Phase 2) | Present: **50** `TEST(` cases (44 delivered + 6 added by QA 2026-11-29: `Result.ValueAndErrorOnRvalue`, `Config.WrongTypedGettersReturnInvalidArgument`, `Config.FromStringTrimsWhitespaceAndKeepsInlineHash`, `Config.SetStringLiteralUsesStringOverloadNotBool`, `Config.SetDoubleAndIntRoundTrip`, `ScopeExit.MoveAssignmentRunsOldCallable`). Count read from the file; pass count is from CI run #18 (93/93) |
| `engine/qcore-logging/src/logging.cpp` | Stream 2 | Present (471 lines); `flush()` now returns `qcore::result<void>` — amendment (1) in §1.3 APPLIED by Stream 2 (`logging.hpp:112`, `logging.cpp:202`; timeout → `err(kInternal, "log flush timed out after 5s", "logging")`) |
| `engine/qcore-logging/tests/test_qcore_logging.cpp` | Stream 2 / QA (Phase 2) | Present: **21** `TEST(` cases (15 delivered + 1 moved in from diagnostics + 5 added by QA 2026-11-29: `LevelNameDefaultsToInfoForUnknownValue`, `RingCapacityZeroStoresNothing`, `EmptySecretIsIgnored`, `SetMinLevelToFatalFiltersEverythingBelow`, `DroppedCountIsZeroWithoutFilePressure`; all 9 `flush()` call sites updated to `EXPECT_TRUE(log.flush().has_value())`). Count read from the file; NOT a pass count |
| `engine/qcore-diagnostics/src/diagnostics.cpp` | Stream 3 | Present (549 lines). **§7.1 blocker RESOLVED by Stream 3 2026-11-29 (verified by QA, see §7.1)** |
| `engine/qcore-diagnostics/src/memory_monitor.cpp` | Stream 3 → Stream 2 (MOVED 2026-11-29) | Now `engine/qcore-logging/src/memory_monitor.cpp` (104 lines). **§7.1 blocker RESOLVED (verified, see §7.1)**; `qcore-logging` CMakeLists already links Psapi on Windows (`GetProcessMemoryInfo`) |
| `engine/qcore-diagnostics/tests/test_qcore_diagnostics.cpp` | Stream 3 / QA (Phase 2) | Present: **11** `TEST(` cases (5 delivered − 1 moved out to logging + 7 added by QA 2026-11-29: `CaptureStackTrace.RespectsMaxFrames`, `WriteCrashReport.EscapesSpecialCharactersInJson`, `WriteCrashReport.EmptyStackAndBreadcrumbsStillWriteValidJson`, `WriteCrashReport.BreadcrumbsAreRedactedInJson`, `CrashHandler.DoubleInstallReturnsError`, `CrashHandler.UninstallWithoutInstallIsSafe`, `CrashHandler.InstallWithEmptyDumpDirectoryReturnsError`). Count read from the file; NOT a pass count. **§7.1 blocker RESOLVED (verified, see §7.1)** |
| `engine/qcore-diagnostics/tools/crash-test/crash_test.cpp` | Stream 3 / QA (Phase 2) | Present. Hardened by QA 2026-11-29: install failure now distinguishes `kUnsupported` (exit 0, nothing to capture) from any other error (prints `error().to_string()`, exit 1 — a bad dump directory can no longer masquerade as a pass); `flush()` discard made explicit via `static_cast<void>`. Exit-code contract unchanged: unhandled 0xC0000005 on Windows (`$LASTEXITCODE` −1073741819); 0 only when capture is unsupported |
| `engine/qcore-diagnostics/tools/crash-test/verify_crash.ps1` | Stream 3 / QA (Phase 2) | Present. Hardened by QA 2026-11-29: gate (a) dump must be **> 1024 bytes** (not just non-empty); gate (b) breadcrumbs must contain **all three** markers (`crash-test-start`/`-armed`/`-crashing`), `exception_address` + `module_base` must be present and non-zero, `timestamp` non-empty, `memory.working_set_bytes > 0`; multi-`.dmp`/`.json` now prints a warning (verify newest only; CI should use a fresh DumpDir); llvm-symbolizer cross-check stays soft-only, never fails the job |

### 1.3 Contract amendments in flight — ALL THREE APPLIED 2026-11-29 (verified by QA)

1. **`logging::logger::flush()` return type — APPLIED by Stream 2.** Now `qcore::result<void> flush()` (`logging.hpp:112`, `logging.cpp:202`); the 5s drain timeout returns `err(kInternal, "log flush timed out after 5s", "logging")`. QA updated all 9 `EXPECT_FALSE(log.flush())` call sites in `test_qcore_logging.cpp` (lines 142, 154, 172, 202, 228, 252, 291, 322, 347) to `EXPECT_TRUE(log.flush().has_value())` — verified by grep: 9 new-form sites, 0 old-form sites. The stale `logging.hpp:10-15` comment was updated by Stream 2 with the amendment.
2. **`.clang-tidy` `HeaderFilterRegex` — APPLIED by the Lead.** Now `'qcore'` (verified by grep, `.clang-tidy:16`).
3. **Memory-monitor move — DONE.** `memory_monitor.hpp` / `memory_monitor.cpp` now live under `engine/qcore-logging/` (verified by directory listing); the include path `qcore/memory_monitor.hpp` is unchanged. QA moved the `MemoryMonitor.CurrentProcessMemoryOk` test from `test_qcore_diagnostics.cpp` to `test_qcore_logging.cpp` (with `#include "qcore/memory_monitor.hpp"` added there and removed from the diagnostics test, which no longer uses it) — verified by grep: logging suite 21 tests (incl. the moved one), diagnostics suite 11 tests, no `MemoryMonitor` remnant in the diagnostics test. The Psapi link the Lead flagged is already present in `engine/qcore-logging/CMakeLists.txt:16-18` (`target_link_libraries(qcore-logging PRIVATE Psapi)` on Windows).

No other engine modules, no Guardian/workers/apps/tools, no empty libraries, no stub files are in Phase 02 scope. No Phase 03 work.

## 2. Pinned versions + verification evidence

Carried forward from Phase 01 (verified there; not re-derived here): vcpkg baseline `ba33ef1a2fb3c6519e819cd767bb8fd1677f1323`; gtest **1.18.0**; clang-tidy **LLVM 22.1.8** (SHA-256 `d96c2cc1736f4eb7fa43cb9bbdf56d93551a9ae0a9aadb9c99c3c3b2b712a234`); MSVC toolset 14.52.37025 / cl 19.52.37029 on the Phase 01 runs; CMake 4.5.0; ninja 1.13.2.

- **No new dependencies in Phase 02.** `vcpkg.json` still lists exactly one dependency: `gtest` (read 2026-11-29). No sentry-native, no crashpad, no JSON library (the crash report writer is hand-rolled), no new vcpkg baseline.
- **Crash backend = in-process WER-style MiniDumpWriteDump handler** (owner decision, Phase 2). Windows SDK DbgHelp only (`MiniDumpWriteDump`, `SymFromAddr`/`SymGetLineFromAddr`, `CaptureStackBackTrace`); zero new dependencies; fully offline. See the comparison table in §5.

## 3. Local validation (Linux sandbox) — stub compile-check only, 2026-11-29

No gtest exists in this sandbox and no vcpkg/gtest is available locally (proven in Phase 01 §3), so **no test was executed locally; Windows CI is the authority for all test results.** What was done instead: all three suites + the crash harness were **compile-checked** with g++ 13.3.0 (`-std=c++20 -Wall -Wextra -c`) against the real headers and a minimal local gtest stand-in (`/tmp/gtest-stub/gtest/gtest.h`, QA-only, never shipped — TEST becomes a plain function, assertions evaluate their operands' types and discard the results). Results:

```
test_qcore_foundation.cpp   (50 tests) — exit 0, 0 errors
test_qcore_logging.cpp      (21 tests) — exit 0, 0 errors
test_qcore_diagnostics.cpp  (11 tests) — exit 0, 0 errors
tools/crash-test/crash_test.cpp          — exit 0, 0 errors
```
The only warnings are `-Wunused-function` for the TEST functions (expected: the stub never calls them — real GTest registers them). The whole src tree also compiles on Linux with the same flags (incl. `diagnostics.cpp`, the moved `memory_monitor.cpp`, and `build_info.cpp` with the CMake-provided `QCORE_BUILD_TYPE`/`QCORE_GIT_COMMIT` defines). `verify_crash.ps1` could NOT be executed locally (no `pwsh`/`powershell` in the sandbox); it was reviewed by reading and its braces/parens/brackets balance (0/0/0). It must be proven by the dedicated CI crash-test job.

An earlier `| head -30` truncated compile run reported exit 2 for two files; re-running without truncation gave exit 0 with 0 errors — the 2 was a SIGPIPE artifact of the truncation, not a compile failure.

## 4. Proof status — PROVEN on CI run #18 (2026-11-29)

All items below were unproven in the skeleton and are now proven by run #18 (https://github.com/ahmedqassimtv-commits/qassimz-core/actions/runs/46284756965, commit `3ddb1de`):

- MSVC compilation of all three modules (`/W4 /permissive- /EHsc /Zc:__cplusplus`) with zero warnings-as-errors under the widened `.clang-tidy` `HeaderFilterRegex: 'qcore'` — proven: clang-tidy build [1/43]–[43/43] complete with zero error lines; `/analyze` clean.
- GTest suites green in debug / release / asan — proven: 93/93 in each of debug (2.63s), release (1.80s), asan (4.19s). Composition: 89 GTest cases (base 7 + foundation 50 + logging 21 + diagnostics 11) + 4 PDB-existence checks = 93 ctest tests.
- Dedicated crash-test CI job on a plain release build (NOT under ASan) — proven: see §6.3 (real `MDMP` dump, symbolized stack, version/commit match, `0xC0000005`, breadcrumbs).
- The two relocations (§1.3) applied and green — proven: memory-monitor test runs in the logging suite (21 tests incl. it); all 9 `flush()` call sites use the `result<void>` form; run #18 green.
- Amendments (1) `flush()` → `result<void>` and (2) widened `HeaderFilterRegex: 'qcore'` green under MSVC + clang-tidy — proven by run #18.

## 5. Design decisions

### 5.1 Diagnostics backend comparison (verified facts as of 2026-11-29)

| Option | Availability at pinned baseline `ba33ef1a` | Windows transport / build | Offline? | Verdict |
|---|---|---|---|---|
| **WER-style MiniDumpWriteDump (chosen)** | Windows SDK DbgHelp — no vcpkg port needed | In-process `SetUnhandledExceptionFilter` + `MiniDumpWriteDump` | Yes — fully offline, zero new dependencies | **Phase 02 backend.** Crash dump + JSON report written locally; symbolization offline against the matching PDB |
| sentry-native 0.17.6 | Exists in vcpkg at `ba33ef1a`; default features `backend`/`transport`/`wer` on Windows & `!static` | Windows transport = WinHTTP | No (upload-oriented; needs a Sentry endpoint) | Not chosen for Phase 02 — adds an upload dependency the offline proof does not need |
| crashpad, version-date 2026-07-02 | Exists at `ba33ef1a`; supports `windows` & `!uwp` | GN build, very heavy | No (upload/aggregation-oriented) | Not chosen for Phase 02 — documented as the **Phase 7 upgrade path**, when upload/aggregation is needed |
| Sentry Native 1.0 | **NO stable release yet** — latest is 1.0.0-beta.2; beta.1 published 2026-11-09; 1.0 makes the native backend default + WER integration | — | — | Not available as a stable dependency; not evaluated further for Phase 02 |

Decision (owner): WER-style handler now; Crashpad documented as the Phase 7 upgrade path when upload/aggregation is needed. No sentry-native / crashpad in `vcpkg.json`.

### 5.2 Other standing decisions (carried forward, not re-decided here)

1. **Crash test = separate subprocess, NOT under ASan**, in a dedicated crash-test CI job on a plain release build. No test in any GTest suite crashes the process.
2. **Offline proof** = real non-empty `.dmp` (`MDMP` magic) + stack symbolized against the matching PDB (llvm-symbolizer from pinned LLVM 22.1.8) containing the crashing function name `deliberate_null_crash` + version/commit match + exception `0xC0000005` + ring-buffer breadcrumbs in the report.
3. **Crash backend behind an interface** (`crash_backend`; `wer_crash_backend` is the one implementation) so a Crashpad/Sentry backend can replace it later without touching callers.
4. **Redaction is fail-closed:** every record is redacted in `log()` BEFORE it is stored in the ring buffer or handed to any sink, so a breadcrumb can never leak a secret into a crash report.
5. **No Guardian. No Phase 03.** Nothing in Phase 02 touches them.
6. **Header ownership:** frozen headers are read-only for QA — a defect in a header is reported to the Tech Lead, never fixed by QA.

## 6. CI runs — observed evidence (2026-11-29)

Every run below was read from the GitHub Actions logs. Runs #15/#16 exist in the Actions history; no evidence was read for them in this phase, so nothing is recorded for them here (nothing is invented).

### 6.1 Run history — the fix saga (runs #7–#14, #17)

| Run | Commit | Overall | Key fact |
|---|---|---|---|
| #7 | `0b702719` | Failure | All jobs failed: C2589 (windows.h `min` macro vs `std::min`; logging.cpp lacked NOMINMAX). Fixed by `9a72cba1`. |
| #8 | `9a72cba1` | Failure | C2039: MSVC `excpt.h` `#define exception_code _exception_code` renamed the struct member. Fixed by renaming the member to `exception_code_hex` (JSON key `"exception_code"` unchanged) in `0cc07f34`. |
| #9 | `0cc07f34` | Failure | build-test GREEN 93/93 ×3 configs; clang-tidy errors (no-op `std::move`; EnumCastOutOfRange STL false positive) fixed by `789eecbb`; crash-test harness crashed correctly but the Actions step failed on `$LASTEXITCODE` semantics — fixed by the ci.yml patch (exit 0 + `if: always()` on verify) in `bdb9812e`. |
| #10 | `789eecbb` | Failure (static-analysis) | 5 clang-tidy errors (try with exceptions disabled, empty catch, int-widening, move-of-const, forwarding-ref ctor). Fixed by `cae6d88b`. |
| #11 | `bdb9812e` | Failure (static-analysis) | **Crash-test FIRST FULLY PROVEN**: dump `qcore-crash-7956.dmp` 40,375 bytes, `MDMP` magic; JSON all fields OK (version 0.1.0, commit bdb9812, exception 0xC0000005, stack contains `deliberate_null_crash`); PDB 6,189,056 bytes; artifact `crash-test-evidence` 1,412,792 bytes (id 15316415940). Static-analysis still failed (same 5 tidy errors as #10). |
| #12 | `cae6d88b` | Failure (static-analysis) | Tidy failed ONLY on `--extra-arg=-fexceptions` (unknown to clang-cl). Fixed by `--extra-arg=/EHsc` + C4005 guards + C6011/C4996 pragmas + `qassimz_configure_test_target()` in `60fc3cae`. |
| #13 | `60fc3cae` — https://github.com/ahmedqassimtv-commits/qassimz-core/actions/runs/46278617209 | Failure | 5/6 jobs green; static-analysis failed 4m 41s. `/analyze`: ZERO warning/error lines. clang-tidy: 5 new errors (diagnostics.cpp:114 throwing-static-init, :521 VirtualCall, :545 NullDereference; logging.cpp:91 exception-escape; config.hpp:26 exception-escape). Fixed by `645fcd0e`. |
| #14 | `645fcd0e` — https://github.com/ahmedqassimtv-commits/qassimz-core/actions/runs/46280912921 | Failure (6m 45s) | 5/6 green; build-test 93/93 ×3; crash-test PASS (dump 38,228 bytes MDMP, PDB 6,213,632 bytes, artifact 1,420,595 bytes, id 15318620228); static-analysis failed — 8 new clang-tidy errors (config.hpp:26 exception-escape persisted; test_qcore_foundation.cpp: 1 unnecessary-copy + 5 use-after-move + 1 empty-catch). Fixed by `9a61f3fe`. |
| #17 | `9a61f3fe` — https://github.com/ahmedqassimtv-commits/qassimz-core/actions/runs/46282570974 | Failure (10m 20s) | static-analysis failed; `/analyze` Success 1m 44s (zero warnings/errors); clang-tidy failed 6m 16s, last step [38/43]; 6 new errors (test_qcore_logging.cpp:38 TempDir exception-escape, :338 inefficient-vector-operation; crash_test.cpp:30 main exception-escape, :51/:55/:74 avoid-endl). Fixed by `3ddb1de2`. |

### 6.2 CI run #18 — CLOSING RUN, ALL 6 JOBS GREEN (2026-11-29)

- Run: https://github.com/ahmedqassimtv-commits/qassimz-core/actions/runs/46284756965
- Commit: `3ddb1de2f4b34753f51d5fb4c928eac1d39b94ef` ("phase02: fix run #17 clang-tidy errors (TempDir try/catch; threads reserve; crash-test main try/catch + no endl + flush)")
- Overall: **Success — 6/6 jobs, 0 failures, 0 skipped. Total duration 9m 26s.**

| Job | Result | Duration | Evidence |
|---|---|---|---|
| build-test (windows-msvc-debug) | Success | 1m 10s | 100% tests passed, 0 failed out of 93 (test time 2.63s) |
| build-test (windows-msvc-release) | Success | 1m 27s | 100% tests passed out of 93 (test time 1.80s) |
| build-test (windows-msvc-asan) | Success | 1m 28s | 100% tests passed out of 93 (test time 4.19s) |
| build-test (windows-msvc-release-cxx23) | Success | 1m 30s | Build (37s) success; Test step skipped by design (0s) |
| static-analysis | Success | 9m 22s | /analyze 1m 32s clean (no errors/warnings); clang-tidy 5m 47s, [1/43]–[43/43] complete, zero error lines; Test (analyzed build) 93/93 (5s, 3.90s) |
| crash-test | Success | 2m 59s | RESULT: PASS (all hard gates passed) — see §6.3 |

Test-count composition (read from the repo + CI logs): 89 GTest cases (base 7 + foundation 50 + logging 21 + diagnostics 11) + 4 PDB-existence `add_test` checks (base, logging, diagnostics, crash-test) = **93 ctest tests** on Windows. The only warnings in the run are 6 identical Node.js 20 deprecation warnings from `actions/checkout@v4` (one per job) — not code warnings.

Tool versions (run #18, as printed): CMake 4.5.0; Ninja 1.13.2; MSVC cl 19.52.37029 for x64; LLVM 22.1.8 (Optimized build); vcpkg 2026-10-29-139f2e3cd0b1b0cb1d7c9e5f51a51e3a25a4f3c1; git 2.56.1.windows.1; runner windows-2025.

### 6.3 Crash-test offline proof (run #18, re-proving run #11)

- Gate (a): dump `qcore-crash-2964.dmp`, 43,460 bytes; magic `MDMP` OK.
- Gate (b): report `qcore-crash-2964.json`, 3,419 bytes; version OK 0.1.0; git_commit OK `3ddb1de`; exception_code OK `0xC0000005`; exception_address OK `0x00007FF743F3E870`; module_base OK `0x00007FF743F30000`; timestamp OK `2026-11-29T16:37:03Z`; memory OK `working_set_bytes=26742784`; stack_trace OK (contains `deliberate_null_crash`); breadcrumbs OK (`crash-test-start`/`-armed`/`-crashing`).
- Gate (c): PDB `qcore-crash-test.pdb`, 6,221,824 bytes.
- Soft-only: llvm-symbolizer cross-check — 3 frames resolved (`diagnostics.cpp:175, 271, 292`), 2 frames `??:0:0`; `deliberate_null_crash NOT found by llvm-symbolizer` (soft check, does not fail the job).
- Artifact: `crash-test-evidence`, 4 files, 1,421,125 bytes (1.36 MB), id 15319222736, SHA-256 `089165350f3ee4c6d9fb4d9b1ba0068bfae54a2fad2d1eae30f8a40b6186d82c`.
- The run's `Run crash test` step printed the three breadcrumbs then `crash-test terminated with 0xC0000005 as expected`.

### 6.4 Polish commit (post-#18) + CI run #20

Polish (this commit, 2026-11-29): `ci.yml` clang-tidy build gains `-- -k 0` (ninja reports ALL tidy errors in one run instead of stopping at the first failing object); `actions/cache` updated v4.3.0 → v6.1.0 (SHA `55cc8345…`, Node 24) in all 8 uses; `SetThreadStackGuarantee(32768)` added to the WER install path (`diagnostics.cpp`, result explicitly discarded via `static_cast<void>`); §7.3(3) corrected to record that `verify_crash.ps1`'s hard gates were proven in runs #11/#18. `actions/checkout` left unchanged — it is already pinned at v7.0.1 (SHA `3d3c42e5…`, latest stable, Node 24), so it cannot be the source of the Node.js 20 warnings in run #18; those came from the Node-20 actions, and after the cache update the remaining Node 20 sources are `ilammy/msvc-dev-cmd` v1 and `actions/upload-artifact` v4.6.2 (SHA `ea165f8d…`, Node 20 — v6 is the first Node 24 major). No change to any frozen public contract (`include/` untouched). Closing verification: CI run #20 on this commit (all 6 jobs — result in the Actions log).

*Correction at Phase 03 close (2026-11-30): this section wrongly said run #19 (the closing run was #20) and wrongly claimed `msvc-dev-cmd` was the only remaining Node 20 source (`upload-artifact` v4.6.2 is also Node 20, verified against its `action.yml` lineage — v4/v5 are Node 20, v6 is the first Node 24 major).* 

## 7. Known issues

### 7.1 RESOLVED — Stream 3 code used identifiers that did not exist in the frozen headers (found by QA read-only review 2026-11-29; FIXED by Stream 3, VERIFIED by QA 2026-11-29)

**Verification (2026-11-29, after Stream 3's fix):** `grep -rn "error_code::" engine/qcore-diagnostics/` → zero matches (exit 1); `grep -rn "crumb\.timestamp\|crumb\.level"` → only the fixed forms `crumb.timestamp_text` (`diagnostics.cpp:413`, `test_qcore_diagnostics.cpp:95`) and `crumb.severity` (`diagnostics.cpp:416`) remain; `grep -rn "errors::" engine/qcore-diagnostics/src/ engine/qcore-diagnostics/tests/` shows the correct namespace used throughout (11 src sites + 3 test sites). The diagnostics library + tests compile on Linux (see §3). Original finding, kept for the record:

The diagnostics stream's implementation and test files were written against an older assumed API. All three findings shared one root cause pattern (stale assumed names) and one fix direction (use the frozen names: `qcore::errors::*`, `record.timestamp_text`, `record.severity`).

1. **`qcore::error_code::*` did not exist — 13 occurrences in 3 files** (`memory_monitor.cpp:58, 71, 93, 99`; `diagnostics.cpp:464, 471, 481, 485, 491, 496, 506`; `test_qcore_diagnostics.cpp:54, 129, 158`). The frozen `error.hpp` defines namespace `qcore::errors` with `kOk…kInternal`; there is no `error_code` type anywhere in the repo.
2. **`logging::record` had no `timestamp` / `level` members — 4 occurrences in 2 files** (`diagnostics.cpp:428, 431`; `test_qcore_diagnostics.cpp:95-96`). The frozen `logging.hpp` defines `timestamp_text` / `severity`. The emitted JSON keys (`"timestamp"`, `"level"`) were correct and matched `verify_crash.ps1`; only the C++ member accesses were wrong.

### 7.2 RESOLVED — crash-test breadcrumb arguments appeared swapped (QA read-only finding 2026-11-29; FIXED by Stream 3, VERIFIED by QA 2026-11-29)

**Verification:** `crash_test.cpp:47-49` now read `info("crash-test-start", "crash-test")`, `info("crash-test-armed", "crash-test")`, `info("crash-test-crashing", "crash-test")` (message first, source second). Original finding, kept for the record: the calls had been `info("crash-test", "crash-test-start")` etc., recording message `"crash-test"` and source `"crash-test-start"` — harmless for the gate as written (`verify_crash.ps1` concatenates source+message) but inverted in the JSON. QA additionally made the `flush()` discard explicit (`static_cast<void>(...flush())`, `crash_test.cpp:50`) and hardened install-failure handling (see §1.2).

### 7.3 Observations from QA's Phase 2 review (not defects; for the Lead's awareness)

1. **Breadcrumb *fields* are dropped from crash reports.** `write_crash_report()` serializes each breadcrumb as timestamp/level/source/message only — the `fields` vector is not emitted (verified by reading `diagnostics.cpp:410-440`). A secret in a field therefore never reaches the JSON (good for redaction), but field context (e.g. a `detail` value) is also lost. Pinned by the test `WriteCrashReport.BreadcrumbsAreRedactedInJson` (asserts `"plain value"` absent). If fields are wanted in reports later, that is a Stream 3 schema decision, not a QA fix.
2. **`flush()` timeout error path is untested.** The 5s drain timeout (`err(kInternal, "log flush timed out after 5s", "logging")`) has no deterministic trigger in a unit test (it would need a stuck writer thread); no test asserts it. The success path is covered by 9 `EXPECT_TRUE(log.flush().has_value())` sites.
3. **`verify_crash.ps1` was never executed locally** (no PowerShell in the sandbox); only read + delimiter-balance checked. Its hard gates are **PROVEN on CI**: first proven by run #11, re-proven by run #18 (`RESULT: PASS (all hard gates passed)` — dump > 1024 bytes, all-three breadcrumb markers, non-zero addresses, `working_set_bytes > 0`; see §6.3).
4. **Test-count note (corrected in the closing edit — the skeleton missed `test_qcore_base.cpp`):** the suites total **89** GTest cases (foundation 50 + logging 21 + diagnostics 11 + base 7); plus 4 PDB-existence `add_test` checks = **93** ctest tests on Windows. Run #18: 93/93 in debug, release, asan, and in the analyzed build.

## 8. Phase 02 success criteria — ALL MET on CI run #18 (2026-11-29)

- [x] All three GTest suites green in debug / release / asan (counts from CI logs, not from this file) — run #18: 93/93 debug (2.63s), 93/93 release (1.80s), 93/93 asan (4.19s). Four test binaries: base 7 + foundation 50 + logging 21 + diagnostics 11 = 89 GTest cases + 4 PDB checks = 93.
- [x] clang-tidy (widened `HeaderFilterRegex: 'qcore'`) + `/analyze` green — run #18: clang-tidy [1/43]–[43/43] zero error lines; `/analyze` clean; analyzed-build tests 93/93.
- [x] Dedicated crash-test job green on a plain release build with the offline proof of §5.2(2) — run #18: PASS all hard gates (§6.3); first proven in run #11, re-proven in run #18.
- [x] Relocations (a) memory-monitor test → logging suite and (b) 9 `flush()` call sites → `result<void>` applied and green — applied and green in run #18 (logging suite 21 tests incl. the moved memory-monitor test).
- [x] Amendments (1) and (2) in §1.3 applied — both applied and green under MSVC + clang-tidy in run #18.
- [x] §7.1 blocker fixed (Stream 3 src + QA test file) — fixed, verified (grep + Linux compile), green in run #18.
- [x] No Phase 03 work started; no Guardian work started — confirmed: nothing in Phase 02 touches them.

*Skeleton drafted by QA Stream 4 (Phase 1 scaffolding) — 2026-11-29. Closed 2026-11-29 on CI run #18: §4, §6 and §8 filled with observed CI evidence only (run URLs, commits, per-job results, test counts, crash-test proof). The auto PR #1 ("Clear clang-tidy failures in static analysis", Copilot session) was closed unmerged and its branch `copilot/fix-static-analysis-failure` deleted after run #18 went green — its fix was superseded by the owner's own fixes. No Phase 03 work started.*
