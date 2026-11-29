# Phase 02 — Foundation & Diagnostics (preparation record)

**Status: DRAFT (QA Stream 4, 2026-11-29) — Stream 2 delivered: `flush()` is now `qcore::result<void>`, memory monitor moved to qcore-logging, both QA relocations applied, QA test extensions complete. NO Phase 02 CI run exists yet; NO test result in this document has been observed on CI. Nothing in this document claims a CI run, a Windows build, or a test result that was not observed.**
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
| `engine/qcore-base/tests/test_qcore_foundation.cpp` | Stream 1 / QA (Phase 2) | Present: **50** `TEST(` cases (44 delivered + 6 added by QA 2026-11-29: `Result.ValueAndErrorOnRvalue`, `Config.WrongTypedGettersReturnInvalidArgument`, `Config.FromStringTrimsWhitespaceAndKeepsInlineHash`, `Config.SetStringLiteralUsesStringOverloadNotBool`, `Config.SetDoubleAndIntRoundTrip`, `ScopeExit.MoveAssignmentRunsOldCallable`). Count read from the file; NOT a pass count — no run has happened |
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

## 4. What is UNPROVEN — TBD

**TBD — to be filled in Phase 2 with real CI evidence.** Items that must be proven before Phase 02 closes:

- MSVC compilation of all three modules (`/W4 /permissive- /EHsc /Zc:__cplusplus`) with zero warnings-as-errors under the widened `.clang-tidy` `HeaderFilterRegex: 'qcore'`.
- GTest suites green in debug / release / asan: foundation (50 tests), logging (21 tests), diagnostics (11 tests incl. the relocated memory-monitor test now in the logging suite) — exact pass counts from the CI logs.
- The dedicated crash-test CI job on a plain release build (NOT under ASan): real non-empty `.dmp` (`MDMP` magic) + stack symbolized against the matching PDB (llvm-symbolizer from pinned LLVM 22.1.8) containing `deliberate_null_crash` + version/commit match + exception `0xC0000005` + ring-buffer breadcrumbs in the report.
- The two relocations (§1.3) applied and green.
- Amendments (1) `flush()` → `result<void>` and (2) widened `HeaderFilterRegex: 'qcore'` green under MSVC + clang-tidy.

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

## 6. CI runs — TBD

**TBD — no Phase 02 CI run exists yet (2026-11-29).** To be filled in Phase 2 with, per run: run URL, commit, overall result, per-job results and durations, test counts per configuration (debug/release/asan), clang-tidy + `/analyze` results, tool versions from the Tool versions steps, and the dedicated crash-test job's evidence (dump size, `MDMP` magic, symbolized stack, Build ID). No run number, link, or result may be entered here without having been read from the Actions log.

### 6a. CI run #TBD — TBD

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
3. **`verify_crash.ps1` was never executed locally** (no PowerShell in the sandbox); only read + delimiter-balance checked. Its new hard gates (dump > 1024 bytes, all-three breadcrumb markers, non-zero addresses, `working_set_bytes > 0`) must be proven by the dedicated CI crash-test job.
4. **Test-count note:** the suites now total 82 tests (foundation 50 + logging 21 + diagnostics 11), up from 64 delivered (44 + 15 + 5). Counts are read from the files; none has passed anywhere yet.

## 8. Phase 02 success criteria — TBD (all unmet as of this skeleton)

- [ ] All three GTest suites green in debug / release / asan (counts from CI logs, not from this file)
- [ ] clang-tidy (widened `HeaderFilterRegex: 'qcore'`) + `/analyze` green
- [ ] Dedicated crash-test job green on a plain release build with the offline proof of §5.2(2)
- [ ] Relocations (a) memory-monitor test → logging suite and (b) 9 `flush()` call sites → `result<void>` applied and green — **applied locally 2026-11-29 (verified by grep); CI-green still pending**
- [ ] Amendments (1) and (2) in §1.3 applied — **both applied (Stream 2 / Lead) and verified; CI-green still pending**
- [ ] §7.1 blocker fixed (Stream 3 src + QA test file) — **fixed and verified (grep + Linux compile); CI-green still pending**
- [ ] No Phase 03 work started; no Guardian work started

*Skeleton drafted by QA Stream 4 (Phase 1 scaffolding) — 2026-11-29. Every fact above was read from a file in the repo or supplied as a verified fact by the Tech Lead; TBD sections are empty on purpose and must only be filled with observed evidence.*
