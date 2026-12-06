# QCore Memory Architecture Proposal

> **RESTRICTION (applies to this whole document).** No measurements, performance changes, dependencies, or host/IPC modifications before Phase 06 is complete and the owner approves a separate step afterwards. Phase 06 is host integration (storage, IPC, worker, security wiring) and gets no instrumentation, probes, placement rules, or performance changes. Everything below that mentions measuring, probing, offloading, allocators, or benchmarks is a proposal for that later, separately approved step only.
>
> **Source note.** The ane-guide license was taken from a README badge. The LICENSE file was not verified, so no text or figures from it may be copied into QCore code or docs. Ideas only. The ANE power and thermal chapters were unread, so no recommendation here rests on them.

**Status:** Research proposal — read-only. No source changes, no new modules, no dependencies installed.
**Date:** 2026-12-05
**Repo state observed:** `github.com/ahmedqassimtv-commits/qassimz-core`, main @ `72dae569b0bbd73b423ac78418bbe8c16954144d`
**Companion docs:** QCORE_ANE_RESEARCH_ADAPTATION.md, QCORE_PERFORMANCE_ARCHITECTURE.md, QCORE_EXECUTION_GRAPH_PROPOSAL.md, QCORE_SCHEDULING_AND_COST_MODEL.md, QCORE_PERFORMANCE_BENCHMARK_PLAN.md

Claim labels: **[QCore-measured]** / **[QCore-pending]** / **[Ref-ANE-measured]** / **[Ref-ANE-decompile]** / **[Theory]** / **[Observation-QCore]** / **[Proposal]**.

**Number hierarchy (applies to every figure in this document).** Our own numbers are the base. [QCore-measured] is what QCore measured itself, on QCore hardware, with the benchmark named, and it is what every statement here stands on; no QCore measurement exists yet. Where a figure is needed before we have one, the text says [QCore-pending] and names the measurement that will produce it, and a borrowed figure never fills that gap. Figures from the Apple ANE research are quoted only as [Ref-ANE-measured] or [Ref-ANE-decompile], attributed to their source, as an external reference from a different project: never a QCore measurement, never a QCore target, never a gate.

---

## 1. The ANE memory lesson

**[Ref-ANE-decompile]** The ANE has a small on-chip working set — about **2 MB** (recovered from HAL register `0x1b8` behavior), organized as **64 banks** with a **16-byte granule**. **[Ref-ANE-measured]** Workloads that fit the on-chip footprint ride the compute roof; workloads that spill collapse to the DRAM roof (~85 GB/s) no matter how much compute the chip nominally has. The compiler's most important job is not picking instructions — it is *carving the working set so it fits*.

**[Theory]** The generalizable principle, restated for ordinary software: **memory performance is a hierarchy problem, and the fix is knowing where your working set sits in the hierarchy, not adding memory machinery.** Before building any memory subsystem, you need per-subsystem attribution: who is allocating, how much, how long-lived. Apple's compiler knows because everything is planned; QCore can know by measuring.

Those three constants (about 2 MB, 64 banks, a 16-byte granule) are [Ref-ANE-decompile] hardware facts about a chip QCore will never run on. They appear here only to explain why the working-set question matters, and no QCore threshold in this document uses them. QCore's own equivalents are [QCore-pending]: B4 in QCORE_PERFORMANCE_BENCHMARK_PLAN.md measures the storage cache across working sets at 50%, 100% and 150% of quota, B5 measures IPC frame cost, and the attribution counters in 3.1 record per-subsystem bytes.

The non-transferable part **[Theory]**: the numbers. 2 MB, 64 banks, 16 B granules are Apple hardware constants. The brief forbids copying them, and nothing in QCore maps to them. What transfers is the *question*: "which of my allocations are hot, and are they evicting each other?"

---

## 2. What QCore has today — and the verdict already reached

**[Observation-QCore]** Existing memory-related infrastructure:

- `qcore-logging/memory_monitor.hpp`: `memory_snapshot { working_set, private_bytes, peak_working_set }`, read via PSAPI on Windows (`/proc` on Linux). Process-wide, cheap, already in use.
- `qcore-host`: samples `sample_diagnostics()` every 5 s on `WM_TIMER`; posts `host.event.memory_warning` at a default 512 MiB threshold; crash reports embed a `memory_snapshot`.
- `qcore-storage`: a real memory governor already — a 256 MiB LRU cache with SHA-256 keys. Eviction is bounded and policy-controlled.
- No custom allocator, no buffer pool, no per-subsystem tracking, no arena, no freelist anywhere in the tree.

**[Proposal] Verdict (carried from QCORE_ANE_RESEARCH_ADAPTATION.md): the memory monitor is sufficient for QCore today. No memory subsystem is justified by any measured evidence.** Everything below is therefore an *extension path with explicit measured triggers*, not a build list.

---

## 3. Proposal: attribution first, allocator only on evidence

### 3.1 Feature: Per-subsystem memory attribution in `qcore-diagnostics` (possible diagnostics extension only)

**Status:** Per-subsystem attribution is only a possible diagnostics extension, deferred until measurements show a need. It is not a justification for a memory subsystem. It also falls under the restriction above: nothing before Phase 06 is complete and the owner approves a separate step.

**Original research concept:** **[Ref-ANE-measured]** The compiler's working-set planning: every buffer's size, lifetime, and placement is known before execution.

**Actual ANE implementation:** Compile-time buffer allocation against the ~2 MB on-chip budget.

**Generalizable principle:** You cannot manage what you cannot attribute. Process-wide `working_set` (what QCore has today) answers "are we big?"; it cannot answer "who grew?".

**QASSIMZ target module:** `qcore-diagnostics` (extension), with call-site tags in `qcore-host`, `qcore-ipc`, `qcore-storage`.

**Windows implementation option:** **[Proposal]** Extend the diagnostics probe API (proposed in QCORE_PERFORMANCE_ARCHITECTURE.md §3.1) with allocation attribution at QCore's own boundaries, not inside the C++ allocator:

- Count and byte-track QCore-level allocations that already pass through owned chokepoints: IPC frame buffers, storage cache entries, JSON document allocations, diagnostics buffers.
- Expose per-subsystem current/peak counters next to the existing `memory_snapshot` sampling, so the 5 s tick records `working_set` **plus** the per-subsystem breakdown.
- No hooks, no interposition, no replacement `malloc` — attribution lives where QCore already owns the buffer lifecycle.

**Expected benefits:** When `host.event.memory_warning` fires (or a crash report lands), the report says *which subsystem* holds the memory. Turns the 512 MiB warning from a smoke signal into a diagnosis.

**Risks:** Incomplete attribution (third-party and STL allocations invisible) — acceptable, because QCore-owned buffers are the controllable part; the warning threshold still watches the process total.

**Dependencies:** Instrumentation proposal (performance architecture doc).

**Compatibility:** Additive to the diagnostics stream; snapshot struct unchanged for existing consumers.

**Benchmark design:** Synthetic load per subsystem (N IPC frames, M cache entries); verify counters track expected bytes within allocator-overhead tolerance.

**Acceptance criteria:** A memory warning or crash report can name the top holding subsystem; counters agree with targeted synthetic allocations.

### 3.2 Feature: Allocator evaluation, behind a flag, only against a measured baseline

**Original research concept:** **[Ref-ANE-measured]** Spilling off-chip is the single biggest ANE performance cliff; allocation placement is destiny.

**Generalizable principle:** The default system allocator is a generalist; a workload with a measured allocator bottleneck can benefit from a specialized allocator. "Measured bottleneck" is doing the work in this sentence.

**QASSIMZ target module:** Build-level concern (CMake option), touching no module's source directly.

**Windows implementation option (carried forward from the Dec 5 research, unchanged):**

1. **[Proposal]** **mimalloc (MIT license)** as an opt-in build flag (`-DQCORE_ALLOCATOR=mimalloc`), linked globally, evaluated **against the default baseline on the same benchmark suite** (QCORE_PERFORMANCE_BENCHMARK_PLAN.md). Adopt only if it wins on QCore's own measured workloads by a pre-agreed margin (suggested: ≥5% on the suite's primary latency or throughput metric without a correctness or memory-footprint regression).
2. **[Proposal]** **moodycamel concurrentqueue (BSD-2)** only when and where measured contention appears — i.e., only if the instrumentation shows lock contention on a handoff queue (the IPC-decode-to-worker handoff would be the first candidate only if a later, separately approved study decides to move decode off the pump thread). Not a global change; a point replacement of one measured-hot queue.
3. **[Proposal]** **Buffer pool / arena:** only on a measured allocator problem in a specific hot path (e.g., per-frame IPC buffer churn showing up as allocation cost in traces). Same pattern as the storage LRU: a bounded pool with explicit quota, built for one measured call site, not a general pool subsystem.

**Expected benefits:** A disciplined path to allocator wins *if they exist* on real QCore workloads, with licenses already cleared (MIT, BSD-2) by the earlier research.

**Risks:** Adopting mimalloc because it is fashionable rather than measured — blocked by the pre-agreed margin rule. Global allocator replacement perturbing unrelated behavior — mitigated by the flag keeping the default build untouched.

**Dependencies:** Benchmark harness + baseline (benchmark plan doc); for moodycamel, a measured contended queue; for a pool, a measured allocation hotspot.

**Compatibility:** Default build unchanged (no external dependency added without the review the brief requires; both licenses were already reviewed in the Dec 5 research).

**Benchmark design:** Full suite (benchmark plan) run default vs mimalloc on identical hardware; moodycamel A/B on the specific contended queue; pool A/B on the specific hotspot.

**Acceptance criteria:** Each adoption has a recorded before/after measurement clearing the margin; otherwise the flag stays off and this stays a proposal.

### 3.3 Explicitly rejected for now

- **[Proposal]** No memory-tracking subsystem, no global allocation hooks, no leak-detector scaffolding in production builds. The monitor + attribution covers the actual need.
- **[Proposal]** No cache-quota changes. The 256 MiB storage LRU and 512 MiB warning threshold stay as-is until attribution data says they are wrong.
- **[Proposal]** No copying of ANE constants (2 MB / 64 banks / 16 B) into anything — not even as tuning defaults. They are hardware facts about a chip QCore will never run on.

---

## 4. Sequencing

| Order | Item | Gate |
|---|---|---|
| 1 | Per-subsystem attribution counters in diagnostics (optional, only if measurements show a need) | Phase 06 complete, owner approval, instrumentation landed |
| 2 | Baseline benchmark suite run on default allocator | Benchmark harness landed |
| 3 | mimalloc flag evaluation | Measured margin on suite |
| 4 | moodycamel at one contended queue | Measured contention |
| 5 | Bounded pool at one hotspot | Measured allocation hotspot |

Each row is gated on the measurement from the row above. If no measurement ever clears its gate, rows 3–5 never happen and QCore's memory architecture stays exactly as it is — which is the correct outcome if the data says so.

---

## 5. Unverified items

- Actual allocator behavior of QCore workloads is unknown (nothing measured yet); the whole doc is structured so that this ignorance is resolved before any allocator change.
- Whether Phase 06's worker handoff will contend on a queue is unknown until it exists and is instrumented.
