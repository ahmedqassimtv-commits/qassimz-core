# Phase 01 — Build Infrastructure (preparation record)

**Status: PUSHED (audit + Phase 01 files on main) — CI RUNS #1–#4 RECORDED BELOW; PHASE 01 COMPLETE (CI fully green on run #4). Latest edits pushed as commit 2496a56b (2026-11-29 ~15:01 EET); Phase 01 closed.**
**CI: RUN #4 SUCCESS — ALL 5 JOBS GREEN (see §6). Nothing in this document claims a CI run, a Windows build, or a test result that was not observed.**

Basis: MASTER SPEC V2.1 + Phase 00 audit (`docs/QASSIMZ_MASTER_AUDIT.md`, §12 Phase 1 plan). Scope is the minimal real slice: build environment + `qcore-base` (version + build info only). The full error/result model, platform, memory and concurrency layers belong to Phase 3.

## 1. Files created (13)

| File | What it does |
|---|---|
| `CMakeLists.txt` | Root build: CMake ≥ 3.28, project `qassimz-core` 0.1.0, C++20 default (`QASSIMZ_CXX_STANDARD` 20/23), options for tests / `/analyze` / clang-tidy / ASan |
| `CMakePresets.json` | Presets v6: 6 configure + 6 build + 6 test presets (debug, release, asan, release-cxx23, analyze, clang-tidy); Ninja; vcpkg toolchain from the `third_party/vcpkg` submodule (since commit `25bbe91`; was `$env{VCPKG_INSTALLATION_ROOT}` before) |
| `vcpkg.json` | Manifest mode: `qassimz-core` 0.1.0, pinned `builtin-baseline`, dependency `gtest` only |
| `cmake/QassimzCompiler.cmake` | The one helper module: `/W4 /permissive- /EHsc /Zc:__cplusplus` (the flag added in `e9a0899a` after run #2 proved `__cplusplus` was 199711L without it), `/analyze` + `/analyze:external-`, ASan flags, clang-tidy wiring (explicit `-DQASSIMZ_CLANG_TIDY_EXE` path wins, else `find_program` from PATH) |
| `engine/qcore-base/CMakeLists.txt` | Static lib `qcore-base` (`version.cpp` + `build_info.cpp`); `QCORE_BUILD_TYPE` / `QCORE_GIT_COMMIT` compile definitions; GTest suite target |
| `engine/qcore-base/include/qcore/version.hpp` | API: `version_major/minor/patch()`, `version_string()`, `engine_name()` |
| `engine/qcore-base/src/version.cpp` | Real implementation: 0.1.0, `"QASSIMZ Core"` |
| `engine/qcore-base/include/qcore/build_info.hpp` | API: `compiler_name/version()`, `cxx_standard()`, `build_type()`, `git_commit()` |
| `engine/qcore-base/src/build_info.cpp` | Real implementation: MSVC/Clang/GCC detection, `__cplusplus`, macro-provided build type + git commit |
| `engine/qcore-base/tests/test_qcore_base.cpp` | 7 real GoogleTest tests, no placeholders, no skips |
| `.github/workflows/ci.yml` | CI: `permissions: contents: read`, 2 jobs (build-test matrix + static-analysis), all actions SHA-pinned, vcpkg `files`-provider cache, pinned LLVM 22.1.8 archive (SHA-256-verified, cached) for clang-tidy in static-analysis |
| `.clang-tidy` | Conservative gate: bugprone, clang-analyzer, modernize-use-nullptr, performance, readability-braces, cppcoreguidelines-special-member-functions; `WarningsAsErrors: '*'`; headers limited to `qcore-base` |
| `.gitignore` | `build/`, `out/`, `vcpkg_installed/`, `.vcpkg-binary-cache/`, `CMakeUserPresets.json`, `.vs/`, standard C++ artifacts |
| `README.md` | Short root README: Phase 1 scope, Windows prerequisites, presets, how to build/test |

No other engine modules, no Guardian/workers/apps/tools, no empty libraries, no stub files were created.

## 2. Pinned versions + verification evidence

### 2.1 vcpkg baseline

- **Baseline SHA:** `ba33ef1a2fb3c6519e819cd767bb8fd1677f1323`
- **Source:** `GET https://api.github.com/repos/microsoft/vcpkg/commits/master` (2026-11-29 ~03:55 UTC) returned this SHA as master HEAD, date `2026-11-27T23:47:10Z`, message `[libczi] Update to 0.73.0 (#55317)`.
- **Independent confirmation:** `git ls-remote https://github.com/microsoft/vcpkg.git` output contains this SHA (it is a ref tip); `get_file_contents` on `versions/g-/gtest.json` at this ref returned the file (blob `271cf6f9…`).
- **Resolved gtest version at this baseline:** **1.18.0** (`version-semver`, port-version 0, git-tree `17742fd5386949217cc8d3c0c562f25282e7fa0e`) — read from `https://raw.githubusercontent.com/microsoft/vcpkg/<baseline>/versions/g-/gtest.json`. gtest is resolved by the baseline, not pinned separately; Google Benchmark is intentionally NOT included (nothing to benchmark yet — later phase).
- Note: the unauthenticated GitHub REST API rate limit (0 remaining) blocked a direct `GET /commits/<sha>` re-check at 03:57 UTC; the two confirmations above (ls-remote + file fetch at the ref) verify the commit exists.

### 2.2 GitHub Actions pins (all by full commit SHA)

| Action | Ref | SHA (40-hex) | Verification |
|---|---|---|---|
| `actions/checkout` | v7.0.1 | `3d3c42e5aac5ba805825da76410c181273ba90b1` | `git ls-remote https://github.com/actions/checkout.git refs/tags/v7.0.1` (lightweight tag → commit directly). Cross-checked: releases API reported latest tag `v7.0.1`. |
| `actions/cache` | v4.3.0 | `0057852bfaa89a56745cba8c7296529d2fc39830` | `git ls-remote` AND the REST tags API agreed exactly on this SHA (two independent methods). |
| `ilammy/msvc-dev-cmd` | v1 | `0b201ec74fa43914dc39ae48a89fd1d8cb592756` | `git ls-remote https://github.com/ilammy/msvc-dev-cmd.git refs/tags/v1` (lightweight tag → commit directly). |

Caution recorded: the GitHub connector's `list_commits` tool ignores a tag passed as `branch` and returns main HEAD instead (proven: `actions/cache` branch `v4.2.4` returned main HEAD `3edfce90…`, not the tag's `0400d5f6…`). The SHAs above come from `git ls-remote` / the tags API, NOT from that tool.

### 2.3 Toolchain sourcing

- **CMake minimum 3.28** (SPEC: CMake + Ninja; presets v6 needs ≥ 3.25 — 3.28 satisfies it). Local sandbox CMake is 3.28.3.
- **MSVC:** the toolset is pinned to **14.52** (cl 19.52.x) via `-vcvars_ver=14.52` in `.github/actions/setup-msvc`, with an assert step that fails on drift (D-30, Order 48). The runner image itself still floats (`windows-latest`); a toolset update now fails loudly at setup instead of silently changing build behaviour. (Phase 1 originally floated the toolset; the pin replaced that decision after a local/CI clang-tidy version mismatch cost two Batch 4 runs.)
- **Ninja:** preinstalled on `windows-latest` runners; the workflow prints `ninja --version` in the Tool versions step.
- **vcpkg sourcing (CHANGED in commit `25bbe91`, after run #1):** the preset no longer uses the runner's preinstalled `C:\vcpkg`. `microsoft/vcpkg` is a Git submodule in `third_party/vcpkg`, pinned to the same commit as `builtin-baseline` (`ba33ef1a…`); the CI checks it out (`submodules: true`), bootstraps `vcpkg.exe` from it (cached by `actions/cache`, key `vcpkg-exe-<os>-ba33ef1a`), and the preset's `toolchainFile` is `${sourceDir}/third_party/vcpkg/scripts/buildsystems/vcpkg.cmake`. The old `VCPKG_INSTALLATION_ROOT` (`C:\vcpkg`) approach failed in run #1 because the runner's checkout predated the pinned baseline.
- **clang-tidy LLVM (PINNED 22.1.8, since commit `e9a0899a`):** `llvmorg-22.1.8` (2026-06-16 — the latest and final 22.1.x release; the newest release overall is 23.1.6, but the owner pinned 22.x), archive `clang+llvm-22.1.8-x86_64-pc-windows-msvc.tar.xz` (822 MB), **SHA-256 `d96c2cc1736f4eb7fa43cb9bbdf56d93551a9ae0a9aadb9c99c3c3b2b712a234`** (from the GitHub release assets table, verified on the release page 2026-11-29; the release body itself lists no hashes). The static-analysis job restores the archive file from `actions/cache` (key `llvm-22.1.8-<os>`), downloads it only on a cache miss (curl + `Get-FileHash` verification, failing the step on mismatch), extracts it to `.llvm-22.1.8`, and passes the explicit path via `-DQASSIMZ_CLANG_TIDY_EXE`. A floating `winget install LLVM.LLVM` (latest) was proposed and then REJECTED by the owner for reproducibility — the v1 patch containing it is dead and was never applied.
- **Dependency caching (no x-gha):** `VCPKG_BINARY_SOURCES="clear;files,${{ github.workspace }}/.vcpkg-binary-cache,readwrite"` + `actions/cache@v4`. Documented basis: Microsoft Learn "Binary Caching" (files provider is the default/supported mechanism; the doc recommends combining vcpkg binary caching with the CI provider's native caching) and the `clear;files,<dir>,readwrite` syntax confirmed by multiple current guides; the x-gha removal is confirmed (current guides state it no longer works with GitHub's cache service). Cache key: `vcpkg-${{ runner.os }}-ba33ef1a-${{ hashFiles('vcpkg.json') }}` — OS + baseline short SHA + manifest hash. (The string `x-gha` appears in `ci.yml` only inside an explanatory comment saying it must NOT be used.)
- **clang-tidy:** relies on the LLVM `clang-tidy` preinstalled on `windows-latest` (verified only by CI — see §4).

## 3. Local validation (Linux sandbox) — commands + real outputs

Local CMake 3.28.3, g++ 13.3.0. No ninja, no system GoogleTest (`find /usr -name "libgtest*"` → empty), no clang-tidy — see §4.

### 3.1 JSON / YAML validation — PASS

```
$ python3 -m json.tool vcpkg.json > /dev/null && python3 -m json.tool CMakePresets.json > /dev/null
JSON OK
$ python3 -c "yaml.safe_load(open('.github/workflows/ci.yml'))"  # + assertions
permissions: {'contents': 'read'}
jobs: ['build-test', 'static-analysis']
all uses SHAs are 40-hex: OK
permissions block OK
```

### 3.2 Preset parsing — PASS (after one real fix found here)

First run FAILED: `outputOnFailure` is not a valid top-level test-preset field. Fixed to the correct nested form `"output": {"outputOnFailure": true}` (6 presets). Afterwards:

```
$ cmake --list-presets            # 6 configure presets listed
$ cmake --list-presets=build      # 6 build presets listed
$ cmake --list-presets=test       # 6 test presets listed
Available configure presets:
  "windows-msvc-debug" / "windows-msvc-release" / "windows-msvc-asan"
  "windows-msvc-release-cxx23" / "windows-msvc-analyze" / "windows-msvc-clang-tidy"
```

### 3.3 Real CMake configure + build of qcore-base (g++, no vcpkg) — PASS

```
$ cmake -S . -B /tmp/qcore-linux-build -DQASSIMZ_BUILD_TESTS=OFF -DCMAKE_BUILD_TYPE=Debug
-- Configuring done (0.4s) / -- Generating done
$ cmake --build /tmp/qcore-linux-build
[ 33%] Building CXX object .../src/version.cpp.o
[ 66%] Building CXX object .../src/build_info.cpp.o
[100%] Linking CXX static library libqcore-base.a
[100%] Built target qcore-base
```

### 3.4 Smoke run of the real API (stand-in for the GTest suite) — PASS

Compiled `/tmp/smoke_qcore.cpp` (asserts on every API function) with
`g++ -std=c++20 -Wall -Wextra -Wpedantic` against `libqcore-base.a`:

```
version: 0.1.0
engine: QASSIMZ Core
compiler: GCC 13.3.0
cxx_standard: 202002
build_type: Debug
git_commit: unknown
SMOKE OK        (exit 0)
```

`build_type: Debug` proves the `CMAKE_BUILD_TYPE` compile definition flows through; `git_commit: unknown` is the honest fallback (this local repo has no commits yet — `git rev-parse` fails and the code falls back instead of inventing a value). On CI, after the push, it will resolve to the real short SHA.

### 3.5 Review checks — PASS

- Every created file re-read after writing: no typos, no wrong paths, no preset-name mismatches (ci.yml preset names ⊆ CMakePresets.json preset names, verified by grep), no CMake variable typos, YAML indentation valid (safe_load), JSON valid (json.tool).
- Audit file untouched: `docs/QASSIMZ_MASTER_AUDIT.md` SHA-256 still `5a7178303596a95d937bbcb0e92b5b705a67d91f4ce3cbfc7b8ac1eaf6ce3c64`.
- Out-of-scope scan: a case-insensitive search of the whole repo for the forbidden out-of-scope terms returned no matches. The isolation rule was respected in every file.
- `git status`: all 13 Phase 1 files untracked; **no commit, no push** (as required).

## 4. What was UNPROVEN — now PROVEN by CI (run #4, see §6)

- **Everything Windows — PROVEN:** MSVC compilation (`/W4 /permissive- /EHsc /Zc:__cplusplus`), the C++23 preset build, Ninja on the runner, the `third_party/vcpkg` submodule checkout + bootstrap, vcpkg installing gtest 1.18.0 from the pinned baseline, binary-cache restore/save, and the ASan test run (ASan runtime DLL on PATH at test time) all WORKED. All 5 jobs green on run #4.
- **The GoogleTest suite** (`qcore-base-tests`, 7 tests): cannot run locally (no gtest in the sandbox), but PROVEN by CI — **7/7 passed in debug, release and asan** on run #4 (the smoke test in §3.4 had proven the same API locally).
- **clang-tidy:** no clang-tidy binary exists in the sandbox; the `.clang-tidy` checks were chosen conservatively and had never executed against this code. Run #2 was the first real run: it FAILED — the runner's clang-tidy is LLVM 20.1.8 while the MSVC STL (toolset 14.52) requires Clang 22+ (`STL1000` static_assert in `yvals_core.h`). PROVEN by run #4: the pinned LLVM 22.1.8 archive (SHA-256 verified, cached) supplies clang-tidy; Build with clang-tidy passed; the MSVC `/analyze` half passed in every run.
- **The workflow file itself:** YAML parses, the pins are verified, and the workflow is now PROVEN green (run #4, all 5 jobs).
- **Tool versions on the runner** (MSVC/cl, Ninja, vcpkg, CMake, clang-tidy): recorded by the CI "Tool versions" steps — see §6 (run #4).

## 5. Design decisions / deviations from the brief

1. **Two analysis presets instead of one combined preset.** The brief asked for one static-analysis job running both clang-tidy and `/analyze`. I kept one job but split it into two presets (`windows-msvc-analyze` and `windows-msvc-clang-tidy`), each configured and built separately. Reason: clang-tidy runs with the MSVC compile commands, and `/analyze` in the same command line is a known interaction risk; splitting isolates failures and keeps each tool's diagnostics unambiguous. No extra job was added.
2. **`QCORE_GIT_COMMIT` is included (not omitted).** Decision: implement it with `execute_process(git rev-parse --short HEAD)` + fallback `"unknown"`. Justification: the value is genuinely useful for diagnostics, and the fallback is honest (proven locally: it returned `"unknown"`). Nothing is ever faked.
3. **VS toolset pinned** (see §2.3; D-30, Order 48). Phase 1 floated it; the pin replaced that decision once a concrete reason existed (a local/CI tool-version mismatch cost two Batch 4 runs), and the assert step makes image drift loud instead of silent.
4. **clang-tidy checks exclude style-only modernize rules** (`use-auto`, `use-using`, `identifier-naming`). Justification: they are style preferences, not bug-finders, and would churn a tiny codebase; the gate stays strict (`WarningsAsErrors: '*'`) on the bug/safety checks that matter now.
5. **`HeaderFilterRegex: 'qcore-base'`** in `.clang-tidy`, so vcpkg-installed gtest headers are never analysed (they would otherwise flood the gate).
6. **Cache key includes the baseline short SHA** (`ba33ef1a`), per the brief, so a baseline change invalidates the binary cache even if `vcpkg.json` is unchanged.
7. **Pinned LLVM 22.1.8 archive instead of a floating `winget install LLVM.LLVM`.** Owner decision (2026-11-29 ~06:59 EET): the floating install breaks reproducibility and can slow or destabilise CI. The static-analysis job downloads the pinned `llvmorg-22.1.8` Windows archive, verifies its SHA-256, caches the archive file (`llvm-22.1.8-Windows`), extracts it to `.llvm-22.1.8`, and points `CMAKE_CXX_CLANG_TIDY` at the extracted binary explicitly. The earlier v1 patch (winget) is dead and was never applied.

## 6. CI run #1 — FAILED (2026-11-29 ~06:27 EET)

**Run:** https://github.com/ahmedqassimtv-commits/qassimz-core/actions/runs/46224844260 — commit `f0a6655`, overall **Failure**, total ~30s. All 5 jobs failed in ~20–25s each at the Configure step; no Build or Test step ever ran (0s each).

| Job | Result | Failed step |
|---|---|---|
| build+test (windows-msvc-debug) | Failure (25s) | Configure (2s) |
| build+test (windows-msvc-release) | Failure (22s) | Configure (1s) |
| build+test (windows-msvc-asan) | Failure (20s) | Configure |
| build+test (windows-msvc-release-cxx23) | Failure (18s) | Configure |
| static-analysis (MSVC /analyze + clang-tidy) | Failure (23s) | Configure + build with /analyze (1s) |

**Root cause (proven from the Configure log):** `vcpkg install` failed because the runner's `C:\vcpkg` checkout (binary version 2026-10-29) does not contain the pinned baseline commit `ba33ef1a2fb3c6519e819cd767bb8fd1677f1323` (2026-11-27): `git show ... versions/baseline.json` exited 128 — `fatal: path 'versions/baseline.json' exists on disk, but not in 'ba33ef1a...'`. vcpkg's own hint: "This may be fixed by fetching commits with `git fetch`".

**Tools PROVEN present (Tool versions step, debug job):** CMake **4.5.0**, ninja **1.13.2**, vcpkg **2026-10-29-139f2e53438b1529e178f6295bc563f4e0de734f**, git **2.56.1.windows.1**, MSVC **Visual Studio 18 Enterprise, toolset 14.52.37025**, Windows SDK **10.0.26100.0**; clang-tidy is present (its `--version` step passed in the static-analysis job — exact version not captured from run #1, to be recorded from run #2). The `cl` line printed only the usage line, not the version (fixed in the patch below). The "Ninja not found / compiler not set" errors are cascade noise from the configure aborting inside `project()` — ninja demonstrably exists (it printed 1.13.2 one step earlier).

**Fix (what actually happened):** the first proposed fix (a `git fetch` step for the runner's `C:\vcpkg`) was SUPERSEDED by the owner at ~06:40 EET with a more professional approach — `microsoft/vcpkg` as a pinned Git submodule (`third_party/vcpkg` @ `ba33ef1a…`, same commit as `builtin-baseline`). Applied in commit `25bbe91` ("phase01: use vcpkg as a pinned submodule (fix run #1)", 2026-11-29T04:46:33Z) together with the two cleanups (split configure/build steps in static-analysis; `cl` version line fixed). The old `ci-fix.patch` (fetch step) is DEAD and was never used. Submodule verified on the repo page (`third_party/vcpkg @ ba33ef1a` → `microsoft/vcpkg/tree/ba33ef1a…`), and run #2 proves the approach works (Configure + Build green in all jobs).

## 6b. CI run #2 — FAILED (2026-11-29 ~06:46 EET)

**Run:** https://github.com/ahmedqassimtv-commits/qassimz-core/actions/runs/46226267750 — commit `25bbe91`, overall **Failure**, total 2m 33s. The submodule fix WORKED: Configure and Build passed in all build+test jobs. The failures moved to Test and clang-tidy.

| Job | Result | Notes |
|---|---|---|
| build+test (windows-msvc-debug) | Failure (1m 58s) | Configure + Build OK; Test failed (6/7) |
| build+test (windows-msvc-release) | Failure (2m 18s) | Configure + Build OK; Test failed (6/7) |
| build+test (windows-msvc-asan) | Failure (2m 03s) | Configure + Build OK; Test failed (6/7) |
| build+test (windows-msvc-release-cxx23) | **Success (2m 29s)** | Configure + Build OK; Test step skipped by design (`run-tests: false`) — no test count from this job |
| static-analysis (MSVC /analyze + clang-tidy) | Failure (1m 52s) | Configure + Build with /analyze OK; **Build with clang-tidy failed**; Test (analyzed build) skipped (previous step failed) |

**Tools PROVEN present (Tool versions steps, run #2):** CMake **4.5.0**, ninja **1.13.2**, **cl 19.52.37029** (the fixed line now prints the real version banner), vcpkg **2026-10-29-139f2e53438b1529e178f6295bc563f4e0de734f**, git **2.56.1.windows.1**, clang-tidy **LLVM 20.1.8**, MSVC **Visual Studio 18 Enterprise, toolset 14.52.37025**, Windows SDK **10.0.26100.0**; gtest **1.18.0** resolved and installed from the pinned baseline (Configure passed; the GTest suite ran).

**GoogleTest results (debug/release/asan — 7 tests each):** 6 passed, 1 failed in each (86%). Passed: `Version.StringIsZeroOneZero`, `Version.ComponentsMatchString`, `Version.EngineNameIsQassimzCore`, `BuildInfo.CompilerNameAndVersionNonEmpty`, `BuildInfo.BuildTypeIsKnownValue`, `BuildInfo.GitCommitNonEmpty`. Failed in all three: `BuildInfo.CxxStandardIsAtLeastCpp20`. Total test time: debug 0.23s, release 0.12s, asan 0.31s.

**Failure 1 — `BuildInfo.CxxStandardIsAtLeastCpp20` (debug/release/asan):** `qcore::cxx_standard()` returned **199711** instead of ≥ 202002L (`test_qcore_base.cpp(33): Expected: (qcore::cxx_standard()) >= (202002L), actual: 199711 vs 202002`). Root cause: MSVC reports `__cplusplus` as 199711L by default; the correct value requires **`/Zc:__cplusplus`**, which our flags lack. The test is CORRECT — it caught a real misconfiguration (without the flag, the engine would report the wrong C++ standard on MSVC; the local Linux smoke test passed only because GCC reports `__cplusplus` correctly). **Proposed fix (awaiting owner approval):** add `/Zc:__cplusplus` to the MSVC flags in `cmake/QassimzCompiler.cmake` (one line, alongside `/W4 /permissive- /EHsc`). It fixes all three jobs; the cxx23 preset (202302L) also satisfies the test.

**Failure 2 — clang-tidy `STL1000` (static-analysis, Build with clang-tidy, 12s):** `yvals_core.h:923:1: error: STL1000: Unexpected compiler version, expected Clang 22 or newer. [clang-diagnostic-error]` (once per file: `build_info.cpp`, `version.cpp`, `test_qcore_base.cpp`; each followed by `34218 warnings and 1 error generated`). Root cause: the runner's clang-tidy is LLVM **20.1.8**, while the MSVC STL in toolset 14.52 requires Clang **22+**. `STL1000` is a `static_assert` inside the STL header — it cannot be suppressed from `.clang-tidy`. The VS-bundled LLVM was NOT relied on (its version is unconfirmed and most likely 21, still < 22). **Proposed fix (awaiting owner approval):** install the latest LLVM in the static-analysis job via WinGet (official `LLVM.LLVM` package, non-interactive `--accept-source-agreements --accept-package-agreements`), point `CMAKE_CXX_CLANG_TIDY` at the installed `clang-tidy.exe`, and print/record its version in the Tool versions step. Same approach as the Mumble project, which fixed this exact error (same MSVC 14.52 headers) by installing the latest LLVM in CI. The `/analyze` half already passes, so only the clang-tidy preset is affected.

**Delivery plan after approval:** ONE combined patch (`cmake/QassimzCompiler.cmake` + `.github/workflows/ci.yml`) for the owner to apply + push in a single commit → run #3.

## 6c. CI run #3 (GitHub numbering) — FAILED (2026-11-29 ~06:55 EET)

**Run:** commit `fca41e3a` "docs: record CI run #2 results and tool versions (Phase 01)", overall **Failure**, total 1m 59s. **Numbering note:** this run exists because the workflow triggers on every push to main (no `paths:` filter) — the docs-only push ran the full CI. It ran the PRE-FIX workflow (identical to run #2's: only the report file changed between `25bbe91` and `fca41e3a`), so the same two run #2 failures are the expected cause (test + clang-tidy); its logs were not inspected in detail because the fix commit `e9a0899a` superseded it the same hour. Our working count had called the next run "run #3"; GitHub numbers it #4.

## 6d. CI run #4 (GitHub numbering; "run #3" in our working count) — SUCCESS (2026-11-29 ~07:05 EET)

**Run:** https://github.com/ahmedqassimtv-commits/qassimz-core/actions/runs/46227615476 — commit `e9a0899a`, overall **Success**, total 3m 6s. **ALL 5 JOBS GREEN — PHASE 01 COMPLETE.** Annotations: 0 errors; only the 5 pre-existing Node.js 20 deprecation warnings.

| Job | Result | Notes |
|---|---|---|
| build+test (windows-msvc-debug) | **Success (52s)** | 7/7 tests, 0.32s |
| build+test (windows-msvc-release) | **Success (58s)** | 7/7 tests, 0.11s |
| build+test (windows-msvc-asan) | **Success (44s)** | 7/7 tests, 0.22s |
| build+test (windows-msvc-release-cxx23) | **Success (1m 06s)** | Configure + Build OK; Test skipped by design (`run-tests: false`) |
| static-analysis (MSVC /analyze + clang-tidy) | **Success (3m 03s)** | /analyze + clang-tidy both green; Test (analyzed build) 1s |

**Pinned LLVM steps (static-analysis, first run — cache miss as expected):** Restore LLVM archive cache 1s — "Cache not found for input keys: llvm-22.1.8-Windows"; Download LLVM 22.1.8 (pinned) 6s — curl fetched the full 822.1 MB archive in ~4s and the SHA-256 check passed (the step only fails on mismatch; no explicit "match" line is printed, and the step succeeded with extraction following); Extract LLVM 22.1.8 1m 07s into `.llvm-22.1.8`; the Post step saved the archive to the cache (17s) for later runs.

**Tools (Tool versions steps, run #4):** CMake **4.5.0**, ninja **1.13.2**, **cl 19.52.37029**, vcpkg **2026-10-29-139f2e53438b1529e178f6295bc563f4e0de734f**, git **2.56.1.windows.1** (debug job — identical to run #2); clang-tidy **LLVM 22.1.8** (static-analysis job — up from 20.1.8 in run #2). MSVC **Visual Studio 18 Enterprise, toolset 14.52.37025**; gtest **1.18.0**.

**GoogleTest results (debug/release/asan — 7/7 each):** 100% tests passed, 0 failed. All seven passed in all three jobs: `Version.StringIsZeroOneZero`, `Version.ComponentsMatchString`, `Version.EngineNameIsQassimzCore`, `BuildInfo.CxxStandardIsAtLeastCpp20` (the run #2 failure — fixed by `/Zc:__cplusplus`), `BuildInfo.CompilerNameAndVersionNonEmpty`, `BuildInfo.BuildTypeIsKnownValue`, `BuildInfo.GitCommitNonEmpty`.

**clang-tidy wiring (run #4):** Configure with clang-tidy log line 93: `-- clang-tidy enabled: D:\a\qassimz-core\qassimz-core\.llvm-22.1.8\bin\clang-tidy.exe`; Build with clang-tidy 27s OK. Both run #2 fixes verified together.

**Phase 01 success criteria (owner's order, 2026-11-29 ~05:52 EET) — ALL MET:** CMake configure success ✓; compilation success ✓; dependencies resolved (gtest 1.18.0 from the pinned vcpkg baseline) ✓; build works on Windows ✓; CI workflow 100% green (run #4, all 5 jobs) ✓; no unused placeholder files (all Phase 1 files are real, buildable/testable components) ✓. **Phase 02 does NOT start automatically — it needs the owner's explicit approval.**

*Updated with CI runs #3–#4 results — 2026-11-29.*
