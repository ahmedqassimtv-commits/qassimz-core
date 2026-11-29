# Phase 01 — Build Infrastructure (preparation record)

**Status: PREPARED LOCALLY — NOT pushed, NOT committed.**
**CI: PENDING — awaiting the owner's explicit push approval; no CI results exist yet. Nothing in this document claims a CI run, a Windows build, or a test result that was not observed.**

Basis: MASTER SPEC V2.1 + Phase 00 audit (`docs/QASSIMZ_MASTER_AUDIT.md`, §12 Phase 1 plan). Scope is the minimal real slice: build environment + `qcore-base` (version + build info only). The full error/result model, platform, memory and concurrency layers belong to Phase 3.

## 1. Files created (13)

| File | What it does |
|---|---|
| `CMakeLists.txt` | Root build: CMake ≥ 3.28, project `qassimz-core` 0.1.0, C++20 default (`QASSIMZ_CXX_STANDARD` 20/23), options for tests / `/analyze` / clang-tidy / ASan |
| `CMakePresets.json` | Presets v6: 6 configure + 6 build + 6 test presets (debug, release, asan, release-cxx23, analyze, clang-tidy); Ninja; vcpkg toolchain via `$env{VCPKG_INSTALLATION_ROOT}` |
| `vcpkg.json` | Manifest mode: `qassimz-core` 0.1.0, pinned `builtin-baseline`, dependency `gtest` only |
| `cmake/QassimzCompiler.cmake` | The one helper module: `/W4 /permissive- /EHsc`, `/analyze` + `/analyze:external-`, ASan flags, clang-tidy wiring |
| `engine/qcore-base/CMakeLists.txt` | Static lib `qcore-base` (`version.cpp` + `build_info.cpp`); `QCORE_BUILD_TYPE` / `QCORE_GIT_COMMIT` compile definitions; GTest suite target |
| `engine/qcore-base/include/qcore/version.hpp` | API: `version_major/minor/patch()`, `version_string()`, `engine_name()` |
| `engine/qcore-base/src/version.cpp` | Real implementation: 0.1.0, `"QASSIMZ Core"` |
| `engine/qcore-base/include/qcore/build_info.hpp` | API: `compiler_name/version()`, `cxx_standard()`, `build_type()`, `git_commit()` |
| `engine/qcore-base/src/build_info.cpp` | Real implementation: MSVC/Clang/GCC detection, `__cplusplus`, macro-provided build type + git commit |
| `engine/qcore-base/tests/test_qcore_base.cpp` | 7 real GoogleTest tests, no placeholders, no skips |
| `.github/workflows/ci.yml` | CI: `permissions: contents: read`, 2 jobs (build-test matrix + static-analysis), all actions SHA-pinned, vcpkg `files`-provider cache |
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
- **MSVC:** no toolset version is pinned. Reasoning: the runner image's default VS toolset is the reproducible choice for CI; pinning a toolset (e.g. `14.44`) would break on the next image update and adds nothing for a Phase 1 proof. `ilammy/msvc-dev-cmd@v1` (default `arch: amd64`) supplies the x64 environment; CMake picks the installed default toolset.
- **Ninja:** preinstalled on `windows-latest` runners; the workflow prints `ninja --version` in the Tool versions step.
- **`VCPKG_INSTALLATION_ROOT`:** confirmed `C:\vcpkg` in the runner-images readmes for BOTH `Windows2022` and `Windows2025` (`actions/runner-images`, `images/windows/Windows202{2,5}-Readme.md`), so the preset works whichever image `windows-latest` currently maps to.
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

## 4. What is UNPROVEN and will only be proven by CI (after the owner's push approval)

- **Everything Windows:** MSVC compilation, `/W4 /permissive- /EHsc`, `/analyze`, ASan (`/fsanitize=address`, incl. the ASan runtime DLL being on PATH at test/discovery time), C++23 preset, Ninja on the runner, `VCPKG_INSTALLATION_ROOT` at configure time, vcpkg installing gtest 1.18.0 from the pinned baseline, binary-cache restore/save.
- **The GoogleTest suite itself** (`qcore-base-tests`, 7 tests): cannot run locally (no gtest in the sandbox). The smoke test in §3.4 proves the same API, but the GTest binary, `gtest_discover_tests`, and the ctest run are CI-only.
- **clang-tidy:** no clang-tidy binary exists in the sandbox; the `.clang-tidy` checks were chosen conservatively but have never executed against this code. The static-analysis job is the first real run.
- **The workflow file itself:** YAML parses and the pins are verified, but no Actions run exists yet. A bad assumption (e.g. `clang-tidy` not on PATH, `cl` banner step behaviour) will only surface in the first run.
- **Tool versions on the runner** (MSVC/cl, Ninja, vcpkg, CMake): recorded only by the CI "Tool versions" step, which has not run.

## 5. Design decisions / deviations from the brief

1. **Two analysis presets instead of one combined preset.** The brief asked for one static-analysis job running both clang-tidy and `/analyze`. I kept one job but split it into two presets (`windows-msvc-analyze` and `windows-msvc-clang-tidy`), each configured and built separately. Reason: clang-tidy runs with the MSVC compile commands, and `/analyze` in the same command line is a known interaction risk; splitting isolates failures and keeps each tool's diagnostics unambiguous. No extra job was added.
2. **`QCORE_GIT_COMMIT` is included (not omitted).** Decision: implement it with `execute_process(git rev-parse --short HEAD)` + fallback `"unknown"`. Justification: the value is genuinely useful for diagnostics, and the fallback is honest (proven locally: it returned `"unknown"`). Nothing is ever faked.
3. **No VS toolset pin** (see §2.3). The brief allowed pinning only with a concrete reason; the concrete reason points the other way (runner-image updates).
4. **clang-tidy checks exclude style-only modernize rules** (`use-auto`, `use-using`, `identifier-naming`). Justification: they are style preferences, not bug-finders, and would churn a tiny codebase; the gate stays strict (`WarningsAsErrors: '*'`) on the bug/safety checks that matter now.
5. **`HeaderFilterRegex: 'qcore-base'`** in `.clang-tidy`, so vcpkg-installed gtest headers are never analysed (they would otherwise flood the gate).
6. **Cache key includes the baseline short SHA** (`ba33ef1a`), per the brief, so a baseline change invalidates the binary cache even if `vcpkg.json` is unchanged.

## 6. CI: PENDING — awaiting owner's explicit push approval

**No CI results exist yet.** After the owner approves the push, the first CI run must record: real cmake/ninja/cl/vcpkg versions from the Tool versions step, configure/build/test outcomes for debug/release/asan/cxx23, the static-analysis job outcome, and the gtest 1.18.0 resolution. **Do not proceed to Phase 02 until that run is green and its results are recorded here.**

*End of Phase 01 preparation record — 2026-11-29.*
