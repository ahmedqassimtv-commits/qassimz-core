# Repository organisation and consistency survey

**Read from:** `main` at `3d192b3` (merge of PR #92, 2026-12-08 06:16 EET, version 0.3.0).
**Method:** every tracked file listed (`git ls-files`, 415 files), every `CMakeLists.txt` read,
every `#include` edge in `engine/` counted, every document's inbound references counted with
`grep -rn`, and the three workflows read end to end.
**Status:** survey and plan. The only changes this document ships with are the additions listed in
§5. Nothing in the tree moved or was renamed.

---

## 1. The tree in numbers

| Measure | Value |
|---|---|
| Tracked files | 415 |
| Working tree (no `.git`) | 6.5 MB |
| C++ sources / headers | 162 `.cpp`, 103 `.hpp` |
| Markdown documents | 37 (29 in `docs/`, 8 elsewhere) |
| Python files | 23 (10 in `.github/scripts/`, 12 in `packages/qassimz_qdt/`, 1 `tools/local_gate.py`) |
| Engine modules | 10 libraries under `engine/` |
| Applications | 3 under `apps/` (`qassimz-host`, `qassimz-ipc-worker`, `qassimz-smoke`) |
| Workflow files | 3 (`.github/workflows/ci.yml`, `engine-register.yml`, `tidy-next.yml`) |
| CI job definitions | 8 in `ci.yml`, plus the `engine-register` gate |
| Build helpers | 4 CMake modules + 1 triplet under `cmake/` |
| Third-party | 1 vendored submodule (`third_party/vcpkg`), 1 runtime dependency (`zlib`) |

The shape is a monorepo with four roots: `engine/` (the libraries), `apps/` (shippable and
verification executables), `packages/` (a non-C++ package: the `.Qdt` reference implementation in
Python), and everything else (docs, build helpers, CI machinery).

## 2. Module map as it stands

| Module | What it is | Files | Depends on | Test suite(s) |
|---|---|---|---|---|
| `qcore-base` | result/error model, config, RAII, version/build info, UTF-8 path text | 16 | — | `qcore-base-tests`, `qcore-foundation-tests` |
| `qcore-logging` | thread-safe logger, redaction, breadcrumbs, memory snapshot | 6 | base | `qcore-logging-tests` |
| `qcore-diagnostics` | crash handler, minidump + JSON report, stack capture | 8 | base, logging | `qcore-diagnostics-tests`, `qcore-crash-test` |
| `qcore-json` | strict JSON parser (objects; arrays opt-in via `parse_options::allow_arrays` since REG-159) | 4 | base | `qcore-json-tests` |
| `qcore-security` | DLL hardening, DPAPI, credential store, Ed25519 signatures, Authenticode, IPC identity | 50 | base | `qcore-security-tests` + 3 probe binaries + standard-user suite |
| `qcore-storage` | atomic files, SQLite database + migrations, settings, cache, recovery journal, rollback guard | 31 | base, security | `qcore-storage-tests`, lock holder |
| `qcore-ipc` | protocol, framing, channel, router, Named Pipes transport, Job Objects | 23 | base, logging, security | `qcore-ipc-tests` |
| `qcore-host` | Win32 window, WebView2, bridge v1, lifecycle/recovery state machines, worker supervisor, storage runtime | 48 | base, logging, security, storage, ipc | `qcore-host-tests`, activation holder |
| `qcore-image` | pixel/colour types, ICC reader, layered document model, codecs (PNG/JPEG/PSD/PSB/TIFF/KRA/XCF/ORA/PDN/SVG/PDF) | 61 | base, logging, zlib | `qcore-image-tests` |
| `qcore-doc` | undoable command + undo stack | 8 | base | `qcore-doc-tests` |

Dependency direction on `main`, read from the `#include` lines and the `target_link_libraries`
blocks: `base <- logging <- diagnostics`, `base <- json`, `base <- security <- storage`,
`base/logging/security <- ipc`, `base/logging <- image`, `base <- doc`, and everything `<- host`.
No module includes another module's `src/` header; the only cross-module private edges are
`qcore-host` and `qcore-ipc` reading their own `src/detail/*.hpp`. The graph is a DAG with no
back edges found.

Every module has the same four-part skeleton: `CMakeLists.txt`, `include/`, `src/`, `tests/`.
That is the strongest consistency property in the tree, and it holds for all ten.

Two modules are Windows-only in whole or in part: `qcore-host` (the library is built only when
`WIN32`; its portable `activation.cpp` and the apps' portable suites are built on Linux through a
separate `elseif(QASSIMZ_BUILD_TESTS)` branch in the root `CMakeLists.txt`), and `qcore-security`,
which builds portable stubs on Linux for the Windows-only translation units
(`*_win32.cpp` / `*_stub.cpp` pairs).

## 3. Findings

Severity is about what breaks, not about taste. **H** = can mislead a reader or corrupt data.
**M** = costs time or invites drift. **L** = cosmetic or a convention with no current victim.

| ID | Sev | Where | What is wrong | Why it matters | Smallest correct fix |
|---|---|---|---|---|---|
| ORG-01 | H | `docs/` (29 files, ~700 KB, one directory) | Five different kinds of document share one flat namespace: phase records, contracts, audits, research proposals, format specs. `MUSE_STANDING_RULES.md` is instructions for the executing agent, not engine documentation. | There is no way to tell which document is normative for a given question, so a reader picks by filename and can land on a superseded proposal. The most-referenced doc (`CI_GUARDRAILS.md`, 29 inbound references) sits beside a research note with none. | Split into `docs/phases/`, `docs/contracts/`, `docs/audits/`, `docs/design/`, `docs/formats/`, `docs/agents/`. **Deferred**, see §6. This PR adds the index that makes the flat tree navigable in the meantime. |
| ORG-02 | H | `docs/` | No entry point: no `docs/README.md`. | 29 documents with no map; a new reader cannot find the API contract, the register, or the CI rules without searching. | Added in this PR. |
| ORG-03 | M | `engine/*/include/qcore/` | Two header layouts. Seven modules use a subdirectory (`qcore/json/`, `qcore/security/`, `qcore/storage/`, `qcore/ipc/`, `qcore/host/`, `qcore/image/`, `qcore/doc/`); three put headers directly under `qcore/` (`build_info.hpp`, `logging.hpp`, `diagnostics.hpp`). | The include path cannot be predicted from the module name, and `docs/ENGINE_API.md` has to describe two shapes. | Move `logging` and `diagnostics` headers under `include/qcore/logging/` and `include/qcore/diagnostics/`; keep `qcore-base` flat as the root of the namespace. **Deferred**: compile-affecting, needs a `REG` entry, and PR #93 adds two modules that already follow the subdirectory rule. |
| ORG-04 | L | `engine/qcore-base/tests/`, target names | Two naming schemes for the same thing: `test_qcore_base.cpp` / `test_qcore_foundation.cpp` with targets `qcore-base-tests` and `qcore-foundation-tests`, versus `test_<module>_<topic>.cpp` everywhere else. | Test and target names are load-bearing: `.github/scripts/expected_counts.json` keys on junit file names and the skip gate keys on suite names. Renaming churns three gate files. | Adopt `test_<module>_<topic>.cpp` for every new file and leave the four existing ones alone until a batch rename can update `expected_counts.json` in the same commit. **Deferred.** |
| ORG-05 | M | `cmake/sync_ui.cmake` and `.github/scripts/sync_ui.py` | One invariant ("the built `ui/` tree must equal the source tree") implemented twice, in two languages: the build uses the CMake script, the CI check uses the Python script. | Two implementations of one rule drift silently, and the rule is a CI gate (D-16) — the failure mode is a gate that passes while the shipped UI differs from the source. | Keep one. The Python one is the checkable one; have the build invoke it, or have the check invoke the CMake script. **Deferred**: touches `ci.yml` and two CMakeLists, needs a `REG` entry. |
| ORG-06 | L | `.ci-artifacts/crash-dialog/` (4 PNGs) | Committed screenshots that nothing in the tree references: no script, no workflow, no document mentions `ci-artifacts` or any of the four filenames. | Dead weight in a repository whose CI already produces screenshots per run, and a hidden top-level directory that looks like build output. | Either delete, or move to `docs/assets/crash-dialog/` and reference it from the crash-dialog test notes. **Deferred**: deleting evidence images is the owner's call. |
| ORG-07 | M | repository root | No `LICENSE` file, although `README.md` states the licence in one line and `.github/workflows/ci.yml` already lists `'LICENSE'` in `paths-ignore` — a path that does not exist. | A public repository whose licence exists only inside a README paragraph is the single most common integration mistake: tooling, mirrors and contributors read `LICENSE`, not prose. | Added in this PR, restating the README's own words verbatim. The owner should confirm or replace it. |
| ORG-08 | M | repository root | No `.gitattributes`. Nine binary fixtures (`*.psd`, `*.psb`, `*.xcf`) and fourteen `.qdt` corpus files have no binary marker, and no text-normalisation rule exists. | Git for Windows installs commonly default `core.autocrlf=true`; without a marker a checkout can rewrite line endings inside a binary fixture and every fixture hash in `tests/fixtures/README.md` breaks with no diff to explain it. | Added in this PR. |
| ORG-09 | L | repository root | `.clang-tidy` exists and is enforced; there is no `.clang-format` and no `.editorconfig`. | Tidy is gated, formatting is convention only, so every new contributor's editor is a coin flip on indentation. | `.editorconfig` added in this PR, matching what the tree actually does (2-space C++, 4-space Python, LF). `.clang-format` **deferred**: it has to be derived from the existing code, and a config that disagrees with it produces a whitespace-only diff across 265 files. |
| ORG-10 | M | `engine/*/README.md` | Eight of ten modules have no README. The two modules in open PR #93 (`qcore-color`, `qcore-interchange`) each add one. | The rule that modules document themselves is being established by the newest work, so the older eight now look like the exception. | Write the eight after #93 lands, to one template (purpose, public headers, dependencies, tests, CI job, state). **Deferred** so the two new ones are not written twice. |
| ORG-11 | M | `tools/`, `.github/scripts/`, `cmake/` | The gate machinery has three homes: `tools/local_gate.py` (52 KB, the local mirror of CI), `.github/scripts/` (20 files: 13 checks, 4 PowerShell helpers, 3 JSON baselines), `cmake/` (4 helper modules). `local_gate.py` hardcodes `.github/scripts/...` paths in at least four places. | Adding one gate means editing up to three roots, and the local mirror can silently stop mirroring if a script moves. | One home (`tools/gates/`), with `ci.yml` and `local_gate.py` both reading from it. **Deferred**: code change, needs a `REG` entry and a full CI run. |
| ORG-12 | L | `engine/qcore-diagnostics/tools/crash-test/` | The only module-level `tools/` directory; the shared `tools/` root holds one file. Two meanings for one word. | A reader cannot tell where a new helper belongs. | Keep the current split and state the rule (a tool only one module builds lives in that module; anything shared lives in `tools/`). Documented in §4; no file moves. |
| ORG-13 | — | `engine/qcore-image/tests/fixtures/`, `packages/qassimz_qdt/tests/corpus/` | **Consistent, no action.** Fixtures live beside the tests that own them, and both directories carry a README that records provenance, upstream commit pin and SHA-256 per file, and both state what is deliberately not covered (no real-application fixtures for layered TIFF, ORA, PDN, KRA; the codecs are covered by round-trip tests only). | — | Use these two READMEs as the template for any future fixture set. |
| ORG-14 | L | `experiments/` | Two README files and no code. `docs/QCORE_PERFORMANCE_BENCHMARK_PLAN.md` describes a benchmark suite (B1–B6) that does not exist yet. | An empty placeholder root reads as abandoned work; it also gives a second place to put code that belongs in a module. | Either fill it with the B1–B6 harness or delete it. **Deferred**: owner's call. |
| ORG-15 | M | `docs/` | No stated language policy. `ENGINE_CHANGE_REGISTER.md` (129 KB) and `QASSIMZ_MASTER_AUDIT.md` are mostly Arabic; `ENGINE_API.md`, `THREAT_MODEL.md`, the contracts and the format specs are English; `CI_GUARDRAILS.md` and `QCORE_BULK_TRANSFER_DESIGN.md` mix both. | A reader needs both languages, and every text search gives different results per document. | State the policy in `docs/README.md` (added in this PR): normative API/contract/format documents in English; the change register and the audit narrative may be Arabic; a document keeps the language it was written in. |
| ORG-16 | L | whole tree | Three prefixes: `qcore-` (engine library), `qassimz-` (shippable or verification app), `qdt`/`QDT_` (the container format), plus `QCORE_` on six design documents and `PHASE_` on seven. | Coherent, but never written down, so the next module can be named anything. | Recorded in §4. No renames. |
| ORG-17 | L | repository root | 14 root entries, including three that are neither source, build nor documentation: `.ci-artifacts/`, `experiments/`, `tools/`. | Acceptable for a monorepo; noted so that a future move does not surprise anyone. | No action. |
| ORG-18 | H | `docs/ENGINE_API.md` | The header says "the eight engine libraries" and there are ten; the dependency-direction line omits `qcore-image` and `qcore-doc`; the `qcore-image` row lists 3 of its 13 public headers; and its section is appended after §5 as an unnumbered heading. | This is the document a new developer reads first, and it understates the engine by two modules — the two that hold the untrusted-input parsers. | **Owned elsewhere**: the README/API rewrite task was already given these three facts. Not touched here to avoid two PRs editing the same lines. |
| ORG-19 | M | `docs/BASE_AUDIT.md` | Says there are 7 production `NOLINT`s; there are 8 (the new one is `apps/qassimz-host/src/crash_notice.cpp:34`). | A suppression inventory that undercounts is the one that hides the next suppression. | **Owned elsewhere** (same README/API task). |
| ORG-20 | L | `.github/CODEOWNERS` | Two rules, both for `.github/` only; `engine/`, `apps/`, `docs/` and `cmake/` have no owner. | With a single human owner this changes nothing today; it stops being true the day a second committer appears. | Leave as is until there is a second committer. No action. |

Counts: four findings fixed in this PR (ORG-02, ORG-07, ORG-08, ORG-09), two owned by another task
(ORG-18, ORG-19), one confirmed healthy (ORG-13), eleven deferred with a named unblocking condition,
and two with no action (ORG-17, ORG-20).

## 4. Target layout

The layout below is what the tree should look like once the open PRs land. It keeps every path that
code, CI or the register hardcodes, and it only regroups what nothing reads by path.

```
qassimz-core/
├── CMakeLists.txt              # unchanged
├── CMakePresets.json
├── vcpkg.json
├── LICENSE                     # added in this PR (ORG-07)
├── .gitattributes              # added in this PR (ORG-08)
├── .editorconfig               # added in this PR (ORG-09)
├── .clang-tidy
├── README.md                   # owned by the README/API task
├── CHANGELOG.md
├── engine/
│   └── qcore-<name>/           # every module: CMakeLists.txt, include/qcore/<name>/,
│       │                       #   src/, tests/, README.md  (base stays flat in include/)
│       └── third_party/        # licence texts for code ported into that module only
├── apps/
│   ├── qassimz-host/           # shippable app: src/, ui/, tests/, manifest, .rc
│   ├── qassimz-ipc-worker/     # shippable app: the isolated worker
│   └── qassimz-smoke/          # verification binary, never shipped
├── packages/
│   └── qassimz_qdt/            # the .Qdt reference implementation (Python), tested on Linux CI
├── docs/
│   ├── README.md               # added in this PR: the index and the rules
│   ├── ENGINE_API.md           # normative: the public surface
│   ├── ENGINE_CHANGE_REGISTER.md   # normative: every engine change adds a REG entry
│   ├── CI_GUARDRAILS.md        # normative: CI design and the lessons behind it
│   ├── IPC_THREADING_CONTRACT.md   # normative: pump-thread ownership
│   ├── THREAT_MODEL.md         # normative: what the security layer defends
│   ├── QDT_V1_FORMAT.md        # normative: the container format
│   ├── phases/                 # PHASE_01..06 records and plans  (deferred, ORG-01)
│   ├── design/                 # QCORE_* proposals and designs   (deferred, ORG-01)
│   ├── audits/                 # QASSIMZ_MASTER_AUDIT, BASE_AUDIT, WINDOWS_CI_FAILURE_FIXES (deferred)
│   ├── formats/                # QDT_ADOBE_FORMAT_COVERAGE (deferred)
│   └── agents/                 # MUSE_STANDING_RULES (deferred)
├── cmake/                      # build helpers and the vcpkg triplet
├── tools/                      # shared tools: local_gate.py (gates move here, deferred ORG-11)
├── third_party/
│   └── vcpkg/                  # the only vendored source, pinned by submodule
├── .github/
│   ├── workflows/              # ci.yml, engine-register.yml, tidy-next.yml
│   ├── actions/                # setup-msvc, clang-tidy-changed
│   └── scripts/                # the CI checks and their baselines
└── experiments/                # fill with B1–B6 or delete (deferred, ORG-14)
```

The rules that make this hold, in the order they should be applied:

1. **A module is a library with four parts.** `CMakeLists.txt`, `include/qcore/<name>/`, `src/`,
   `tests/`. A tool that only that module builds lives in that module's `tools/`; anything shared
   goes to the root `tools/`.
2. **Normative documents stay at `docs/` top level.** Anything a check, a workflow or the register
   reads by path does not move, ever: `ENGINE_CHANGE_REGISTER.md` (hardcoded in
   `.github/scripts/check_engine_register.py:25`), `CI_GUARDRAILS.md` (referenced from
   `cmake/QassimzCompiler.cmake`, the PR template and `ci.yml`), `ENGINE_API.md`, the contracts.
3. **Everything else in `docs/` is grouped by kind**, and a document's kind decides its directory.
   A superseded document is deleted, not archived in place.
4. **Fixtures live beside the tests that own them**, with a README that records provenance, the
   upstream pin and the SHA-256 of every binary.
5. **Licence texts for ported code live in the module that ports them** (`engine/<module>/third_party/`),
   and the root `third_party/` holds vendored source only.
6. **Prefixes mean something**: `qcore-` is an engine library, `qassimz-` is an executable that can
   ship, `qdt` is the container format. New work takes the prefix that matches what it is.

## 5. What this PR changes

Four additions and one document, no moves, no renames, no edits to an existing file:

| File | Why |
|---|---|
| `docs/README.md` | The index (ORG-02) and the language and placement rules (ORG-15). |
| `docs/REPO_ORGANISATION.md` | This survey and plan. |
| `LICENSE` | Restates the licence already stated in `README.md`, at the path `ci.yml` already expects (ORG-07). |
| `.gitattributes` | Binary markers for the fixtures and one normalisation rule (ORG-08). |
| `.editorconfig` | Records the indentation and encoding the tree already uses (ORG-09). |

**Nothing moved.** Every move in §4 that is marked deferred is deferred for a reason that a merge
would not fix today: two open PRs (#92, #93) add four new documents at the flat `docs/` path, so a
move now would be half-undone within the week and the four new files would have to be moved again.
The four hardcoded paths in rule 2 are a separate, mechanical change that belongs with the CI work,
not with a documentation PR.

## 6. Deferred, with the condition that unblocks each one

| Finding | What is deferred | Unblocked when |
|---|---|---|
| ORG-01 | `docs/` split into subdirectories, all cross-links updated | PR #92 and PR #93 are merged (they add 4 documents at the flat path), and the four hardcoded paths in rule 2 are re-checked in the same commit |
| ORG-03 | `logging` and `diagnostics` headers moved under `include/qcore/<name>/` | PR #93 is merged (it adds two modules that follow the subdirectory rule), and the move ships with a `REG` entry and a full CI run |
| ORG-04 | Test file and target rename to one scheme | `expected_counts.json` and the skip/count gates are updated in the same commit |
| ORG-05 | One UI-sync implementation | A `REG` entry exists for the CI change, and `local_gate.py`'s four hardcoded paths are updated |
| ORG-06 | `.ci-artifacts/` deleted or moved | The owner decides whether the four crash-dialog screenshots are evidence worth keeping |
| ORG-09 | `.clang-format` | A config is generated from the current tree (`clang-format --style=file` derived from the existing code) and a dry run shows no whitespace-only churn beyond what is intended |
| ORG-10 | Eight module READMEs | PR #93 is merged, so all ten can be written to one template |
| ORG-11 | Gate scripts consolidated into `tools/gates/` | A dedicated PR with a `REG` entry, because it edits `ci.yml`, `local_gate.py` and every script path at once |
| ORG-14 | `experiments/` filled or deleted | The B1–B6 benchmark harness is scheduled, or the owner drops the directory |
| ORG-18, ORG-19 | `ENGINE_API.md` and `BASE_AUDIT.md` corrections | Owned by the README/API rewrite task already in flight |

## 7. What this survey did not cover

- Whether every module is exercised by a CI job, and whether any code path is untested: that is the
  separate audit of what does not run. This survey only checked the placement and naming of what
  exists, and confirmed that every `tests/*.cpp` file in the tree is named in its module's
  `CMakeLists.txt` (none is orphaned).
- Whether the dependency graph is acyclic under template instantiation and link order rather than
  under `#include` lines. The `#include` graph is a DAG; link order was not simulated.
- The contents of `third_party/vcpkg` (a submodule, not checked out in this survey).
