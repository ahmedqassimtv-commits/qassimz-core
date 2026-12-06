# QCore Execution Graph Proposal

> **RESTRICTION (applies to this whole document).** No measurements, performance changes, dependencies, or host/IPC modifications before Phase 06 is complete and the owner approves a separate step afterwards. Phase 06 is host integration (storage, IPC, worker, security wiring) and gets no instrumentation, probes, placement rules, or performance changes. Everything below that mentions measuring, probing, offloading, allocators, or benchmarks is a proposal for that later, separately approved step only.
>
> **Source note.** The ane-guide license was taken from a README badge. The LICENSE file was not verified, so no text or figures from it may be copied into QCore code or docs. Ideas only. The ANE power and thermal chapters were unread, so no recommendation here rests on them.

**Status:** Research proposal — read-only. No source changes, no new modules, no dependencies installed.
**Date:** 2026-12-05
**Repo state observed:** `github.com/ahmedqassimtv-commits/qassimz-core`, main @ `72dae569b0bbd73b423ac78418bbe8c16954144d`
**Companion docs:** QCORE_ANE_RESEARCH_ADAPTATION.md, QCORE_PERFORMANCE_ARCHITECTURE.md, QCORE_MEMORY_ARCHITECTURE.md, QCORE_SCHEDULING_AND_COST_MODEL.md, QCORE_PERFORMANCE_BENCHMARK_PLAN.md

Claim labels: **[QCore-measured]** / **[QCore-pending]** / **[Ref-ANE-measured]** / **[Ref-ANE-decompile]** / **[Theory]** / **[Observation-QCore]** / **[Proposal]**.

**Number hierarchy (applies to every figure in this document).** Our own numbers are the base. [QCore-measured] is what QCore measured itself, on QCore hardware, with the benchmark named, and it is what every statement here stands on; no QCore measurement exists yet. Where a figure is needed before we have one, the text says [QCore-pending] and names the measurement that will produce it, and a borrowed figure never fills that gap. Figures from the Apple ANE research are quoted only as [Ref-ANE-measured] or [Ref-ANE-decompile], attributed to their source, as an external reference from a different project: never a QCore measurement, never a QCore target, never a gate.

---

## 1. The ANE execution model, and what it is actually for

**[Ref-ANE-decompile]** A program for the Apple Neural Engine is a **compiled, static execution graph**: the model is compiled once into a fixed schedule of operations with pre-planned memory, then dispatched many times. The compiler decides fusion, buffer placement, and ordering before any data flows. **[Ref-ANE-measured]** The economics behind that design:

- One dispatch has a **0.23 ms floor**. Tiny work dispatched alone runs at ~98% overhead.
- Fusing 32 layers into one graph amortizes ~222 µs of setup to **~6.3 µs per op**. Fusion is not a micro-optimization; it is the difference between the engine being worthless and worthwhile.
- The graph is *static* because replay cost must be near zero — all decisions are paid once, at compile time.

Every figure in that list is [Ref-ANE-measured]: it describes Apple's engine in another project and is quoted only as the economics that explain the design. None of it is a QCore number and no QCore threshold uses it. QCore's own floor is [QCore-pending]: B2 in QCORE_PERFORMANCE_BENCHMARK_PLAN.md measures the real pump-thread-to-worker handoff and B3 measures per-handler cost. The trigger numbers in 3.1 (at least 3 steps, at least 1 ms or 5% of wall time, at least 90% shape stability) are [Proposal] thresholds to be set against that baseline, not borrowed from Apple.

**[Ref-ANE-decompile]** A second, quieter lesson: **validator-accepts does not mean runs.** Apple's compiler accepts operations (3D convolution, top-k, sort, dynamic slice) that then fail or silently fall back at run time. Capability validation happens per compiled graph, by actually running it — not by trusting the front-end's yes.

**[Theory]** The generalizable principles, in order of importance to QCore:

1. **Compile once, dispatch many** — pay decision costs once, replay cheaply.
2. **Dispatch has a floor** — batching decisions must know the floor and refuse uneconomic granularity.
3. **Fusion economics** — merge adjacent work when the per-op saving beats the flexibility cost.
4. **Static graph for the hot path** — no per-run re-planning on the path that runs thousands of times.
5. **Validate capability by execution** — never trust a declaration; run the smallest real instance and observe.

---

## 2. What QCore has today

**[Observation-QCore]** QCore has no execution graph, no task system, no scheduler, no pipeline abstraction. The execution units that exist are:

- Pump-thread message handlers (`qcore-ipc`, `qcore-host`) — sequential, inline, one-at-a-time by contract (`docs/IPC_THREADING_CONTRACT.md`).
- A 5 s `WM_TIMER` diagnostics tick on the same thread.
- Storage cache lookups (synchronous, LRU).
- Phase 06 (in progress, off-limits to modification) will add host-side integration of IPC, workers, and storage.

**[Observation-QCore]** Nothing in the repo has fan-out/fan-in dependencies, and no workload currently needs more than "handle message, respond."

---

## 3. Proposal: defer the graph; define the trigger that would justify it

### 3.1 Feature: No execution-graph module now; a small in-process task/dependency graph only when measured need appears

**Original research concept:** Compiled static graphs with fusion, per the ANE compiler.

**Actual ANE implementation:** Private `Espresso`/ANE compiler stack; graph compiled to fixed schedule; replay through the HAL.

**Generalizable principle:** A graph abstraction earns its complexity when there is *repeated* multi-step work with *stable shape* whose *per-step dispatch cost is measurable and significant*. All three conditions are measurable — none is a guess.

**QASSIMZ target module:** None today. If the trigger fires: an internal header-only facility inside the module that owns the hot path (most likely `qcore-host` or a future worker support module), **not** a new `qcore-compute`.

**Windows implementation option (when triggered):** A minimal in-process graph:

- Nodes = typed steps with a measured cost (from the diagnostics probes proposed in QCORE_PERFORMANCE_ARCHITECTURE.md).
- Edges = data dependencies; topological order fixed at build time.
- "Compilation" = one-time planning: order, which steps fuse into one worker dispatch, which buffers persist between runs.
- Replay = walk the fixed order; no per-run decisions.

Trigger conditions, all measurable after instrumentation lands:

1. A repeated multi-step sequence (≥3 steps) appears in production traces, **and**
2. The sequence runs often enough that per-step overhead sums to ≥1 ms or ≥5% of its wall time, **and**
3. The sequence's shape is stable (same DAG ≥90% of runs).

**Expected benefits:** If the trigger fires, QCore gets fusion economics on its own terms: fewer cross-thread hops, reused buffers, one planning pass. If it never fires, QCore never pays for a graph it doesn't need.

**Risks:** Building early out of enthusiasm — the whole point of this proposal is the trigger. Building too small to matter — mitigated by requiring condition 2's measured overhead floor.

**Dependencies:** Instrumentation (QCORE_PERFORMANCE_ARCHITECTURE.md §3.1) must exist first, because all three trigger conditions read from it.

**Compatibility:** No public API changes in either case.

**Benchmark design:** If built: synthetic 8-step chain, measure per-run overhead vs the equivalent un-graphed sequence; fusion on/off comparison; planning time measured once (must be <1% of one replay at steady state... measured, not asserted).

**Acceptance criteria:** The trigger conditions are written into the diagnostics dashboard/report as explicit checks. The graph facility is built only after all three conditions show in measured data; until then this proposal stays dormant.

### 3.2 Feature: Capability validation by execution (a design idea only; not a new Phase 06 requirement)

**Original research concept:** **[Ref-ANE-decompile]** Apple's validator accepting ops that later fail at run time.

**Generalizable principle:** Declared capability is a claim; executed capability is a fact.

**QASSIMZ target module:** `qcore-host` / `qcore-ipc` handshake paths, and any future negotiation point.

**Windows implementation option:** **[Proposal]** Where QCore negotiates with hosted processes or peers (IPC channel setup, storage capability, future worker kinds), the *first real exchange* doubles as the capability check: send the smallest real frame / do the smallest real operation and observe success, rather than trusting version or feature flags alone. This is not a new Phase 06 requirement and adds no Phase 06 scope. It is a design idea for the owner to consider after Phase 06.

**Expected benefits:** Eliminates the "validator says yes, runtime says no" class of bug before it exists in QCore.

**Risks:** Negligible; the first real exchange happens anyway.

**Dependencies:** None.

**Compatibility:** Strengthens the existing IPC threading contract without changing it.

**Benchmark design:** Negative tests: peer claims capability X but fails at X; verify detection at first exchange, not later.

**Acceptance criteria:** Capability mismatches surface at handshake/first-use with a clear diagnostic, never as a mid-stream failure.

---

## 4. Explicitly rejected for now

- **[Proposal]** No persistent cross-process graph, no DSL, no graph serialization format. The ANE needs a serialized compiled form because a separate engine executes it; QCore has no separate engine.
- **[Proposal]** No dynamic replanning / JIT. **[Ref-ANE-measured]** The static-graph choice is what makes replay cheap; dynamic re-planning is the cost center the ANE compiler exists to eliminate.
- **[Proposal]** No GPU-style kernel fusion machinery. Fusion for QCore means "do adjacent steps in one dispatch on one thread," nothing more.

---

## 5. Unverified items

- The Phase 06 worker design (in progress, not read beyond public docs) may already contain a sequence that meets the trigger conditions — the instrumentation data will answer this; this proposal does not pre-empt it.
- ANE guide chapters on the compiler internals beyond what is cited here were read at summary level only.
