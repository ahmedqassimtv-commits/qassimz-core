# Documentation index

What is in `docs/`, which document is authoritative for what, and the rules a new document follows.
The survey behind the planned grouping is [`REPO_ORGANISATION.md`](REPO_ORGANISATION.md).

## Normative documents

These are contracts. If code and one of these disagree, the disagreement is a defect in one of them
and gets fixed, not worked around.

| Document | It is authoritative for |
|---|---|
| [`ENGINE_API.md`](ENGINE_API.md) | The public engine surface: libraries, headers, namespaces, the result/error model, error-code ranges, threading rules per component. |
| [`ENGINE_CHANGE_REGISTER.md`](ENGINE_CHANGE_REGISTER.md) | Every change that touched `engine/` or changed a tunable value, as `REG-xxx` entries with the PR, the reason, the files and how to review or adjust it. A PR that changes `engine/` adds an entry in the same PR (`.github/scripts/check_engine_register.py` enforces it). |
| [`CI_GUARDRAILS.md`](CI_GUARDRAILS.md) | How CI is built, what each gate refuses, and the record of the failures each guardrail exists to catch. §7 holds the phase closure records and the docs-only PR rule. |
| [`IPC_THREADING_CONTRACT.md`](IPC_THREADING_CONTRACT.md) | Which thread owns the IPC channel, router and transport, and when they may be constructed, called and destroyed. |
| [`THREAT_MODEL.md`](THREAT_MODEL.md) | What the security layer defends against, and what it explicitly does not. |
| [`QDT_V1_FORMAT.md`](QDT_V1_FORMAT.md) | The `.Qdt` v1 container format: structure, manifest, entry table, integrity, limits, error codes. The Python reference implementation in `packages/qassimz_qdt/` and the golden corpus under `packages/qassimz_qdt/tests/corpus/` are normative alongside it. |
| [`build/configuration-matrix.md`](build/configuration-matrix.md) | The build configuration matrix: which runtime library and `_ITERATOR_DEBUG_LEVEL` each configuration pins, which Skia artifact each configuration consumes, how to fetch or build those artifacts, and the rule that the pinned Skia commit changes only through a deliberate bump that runs the full matrix. |

## Phase records

The as-built record of each phase, including the plan each phase was approved against. They are
history: read them to understand why something is shaped the way it is, not to learn the current
state.

| Document | Covers |
|---|---|
| [`PHASE_01_BUILD_INFRASTRUCTURE.md`](PHASE_01_BUILD_INFRASTRUCTURE.md) | CMake, vcpkg manifest mode, presets, the first CI matrix. |
| [`PHASE_02_FOUNDATION_AND_DIAGNOSTICS.md`](PHASE_02_FOUNDATION_AND_DIAGNOSTICS.md) | `qcore-base`, `qcore-logging`, `qcore-diagnostics`. |
| [`PHASE_03_PLAN.md`](PHASE_03_PLAN.md) | The approved architecture plan for the native host (kept as the as-built record). |
| [`PHASE_03_FOUNDATION_AND_HOST.md`](PHASE_03_FOUNDATION_AND_HOST.md) | The Win32 + WebView2 host, bridge v1, lifecycle and recovery. |
| [`PHASE_04_IPC_PLAN.md`](PHASE_04_IPC_PLAN.md) | IPC protocol, framing, channel, router, Named Pipes transport, Job Objects. |
| [`PHASE_05_SECURITY_AND_STORAGE.md`](PHASE_05_SECURITY_AND_STORAGE.md) | DLL hardening, DPAPI, Ed25519, atomic storage, SQLite with migrations. |
| [`PHASE_06_HOST_INTEGRATION.md`](PHASE_06_HOST_INTEGRATION.md) | Wiring storage, worker supervision and worker verification into the host. |
| [`V0_2_1.md`](V0_2_1.md) | The `v0.2.1` hardening scope and what closed it. |

## Decisions (ADRs)

Architecture decision records live in [`adr/`](adr/). A record's status line says whether the decision is taken; a proposed record is a question for the owner, not a commitment.

| Document | Status | Covers |
|---|---|---|
| [`adr/ADR-001-codec-boundary.md`](adr/ADR-001-codec-boundary.md) | Accepted 2026-12-11; superseded 2026-12-12: LGPL-only, dynamically linked, replaceable DLLs | FFmpeg behind `qcore-codec`. The licence decision is recorded and the dependency links; the decode surface is the next item. |

## Audits and open items

| Document | Covers |
|---|---|
| [`QASSIMZ_MASTER_AUDIT.md`](QASSIMZ_MASTER_AUDIT.md) | The Phase 00 audit of the monorepo that the whole engine plan came from. |
| [`BASE_AUDIT.md`](BASE_AUDIT.md) | The BASE-01 audit of four units plus the production `NOLINT` inventory. |
| [`WINDOWS_CI_FAILURE_FIXES.md`](WINDOWS_CI_FAILURE_FIXES.md) | The Windows CI failures fixed in one branch, run by run. |
| [`ACCEPTED_OPEN_ITEMS.md`](ACCEPTED_OPEN_ITEMS.md) | What the project knowingly closes without: GAP-02 (the real Defender lock smoke), the manual host run, and Issues #33–#35 (runtime revocation delivery, deferred to the updater phase). |
| [`DEFENDER_SMOKE_PLAN.md`](DEFENDER_SMOKE_PLAN.md) | The manual steps that close GAP-02 on a real Windows machine. |

## Designs and research proposals

Nothing in this group is implemented because it is written down. Each one names its own trigger
before work starts, and several explicitly reject the thing they studied.

| Document | Covers |
|---|---|
| [`QCORE_BULK_TRANSFER_DESIGN.md`](QCORE_BULK_TRANSFER_DESIGN.md) | BULK-01: how to move large payloads across the IPC boundary (chunked streaming, shared memory, handle duplication), with the security decision that must not be taken silently. Section 6, the `/results/<transfer_id>` return path to the page, is a frozen contract as of E0 (2026-12-12); its implementation is E1 work (REG-235, two days). |
| [`QCORE_PERFORMANCE_ARCHITECTURE.md`](QCORE_PERFORMANCE_ARCHITECTURE.md) | Where to add instrumentation and what not to architect before measuring. |
| [`QCORE_PERFORMANCE_BENCHMARK_PLAN.md`](QCORE_PERFORMANCE_BENCHMARK_PLAN.md) | The B1–B6 benchmark suite and its methodology rules. |
| [`QCORE_MEMORY_ARCHITECTURE.md`](QCORE_MEMORY_ARCHITECTURE.md) | Per-subsystem memory attribution first; an allocator only against a measured baseline. |
| [`QCORE_SCHEDULING_AND_COST_MODEL.md`](QCORE_SCHEDULING_AND_COST_MODEL.md) | A placement rule for pump-thread versus worker work. |
| [`QCORE_EXECUTION_GRAPH_PROPOSAL.md`](QCORE_EXECUTION_GRAPH_PROPOSAL.md) | Why an execution graph is deferred, and the trigger that would justify one. |
| [`RHI_INTERFACE_PROPOSAL.md`](RHI_INTERFACE_PROPOSAL.md) | The proposed RHI surface (device, queue, texture, buffer, pipeline, command list, fence) and the four questions the owner has to answer before a header is written. Proposal only: not approved, nothing implemented. |
| [`ORDER-65.md`](ORDER-65.md) | ORDER 65 spec (record, not a decision): target L0-L5 layering, plugin host and ABI, property and project model, staged build plan. |
| [`QCORE_ANE_RESEARCH_ADAPTATION.md`](QCORE_ANE_RESEARCH_ADAPTATION.md) | Which performance-engineering ideas from Apple Neural Engine research transfer to a Windows engine. Ideas only; no code was reused. |

## Format coverage

| Document | Covers |
|---|---|
| [`QDT_ADOBE_FORMAT_COVERAGE.md`](QDT_ADOBE_FORMAT_COVERAGE.md) | The format coverage table, the Photoshop-class target, the porting posture, the strict no-silent-loss rule, and the corpus and round-trip requirements. |
| [`FILMCRAFT_STAGE3_INVENTORY.md`](FILMCRAFT_STAGE3_INVENTORY.md) | ORDER 64 Stage 3: the inventory gate for `engine/qcore-filmcraft`, listing exactly what `qcore-image` decodes and encodes today, and the three contradictions with the order that need an owner decision before Stage 4. |
| [`QDT_V1_FORMAT.md`](QDT_V1_FORMAT.md) | The container format itself (see normative documents). |
| [`AEX_FIXTURES.md`](AEX_FIXTURES.md) | The `.aex` fixture convention (local, gitignored, never committed) and the facts three real Adobe modules showed about their export tables, resources and version strings (ORDER 66 Stage 0/1). |
| [`FEATURES.md`](FEATURES.md) | Engine feature inventory (record, not a decision): what each existing module does today, with planned modules marked planned. |

## Instructions for the executing agent

| Document | Covers |
|---|---|
| [`MUSE_STANDING_RULES.md`](MUSE_STANDING_RULES.md) | Recurring mistakes already made on this repository, each with the run or PR that proves it, and the behaviour that replaces it. Referenced from §16 of `CI_GUARDRAILS.md`. |

## Rules for adding a document

1. **Normative documents stay at the top level of `docs/`.** Anything a check, a workflow or the
   change register reads by path never moves: `ENGINE_CHANGE_REGISTER.md`,
   `CI_GUARDRAILS.md`, `ENGINE_API.md`, the contracts.
2. **Everything else is grouped by kind** once the deferred split in
   [`REPO_ORGANISATION.md`](REPO_ORGANISATION.md) §4 is carried out: `phases/`, `audits/`,
   `design/`, `formats/`, `agents/`.
3. **A superseded document is deleted, not archived in place.** The change register is the record of
   what happened; a stale plan that still reads as current is a trap.
4. **Language policy.** Normative API, contract and format documents are written in English. The
   change register and the audit narrative may be Arabic. A document keeps the language it was
   written in; translations are separate documents and say so.
5. **Every document names what it is** in its first paragraph: normative, record, proposal, or
   instructions. A proposal that could be mistaken for a decision is the most expensive kind of
   document in this tree.
