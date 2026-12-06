# QCore Scheduling and Cost Model Proposal

> **RESTRICTION (applies to this whole document).** No measurements, performance changes, dependencies, or host/IPC modifications before Phase 06 is complete and the owner approves a separate step afterwards. Phase 06 is host integration (storage, IPC, worker, security wiring) and gets no instrumentation, probes, placement rules, or performance changes. Everything below that mentions measuring, probing, offloading, allocators, or benchmarks is a proposal for that later, separately approved step only.
>
> **Source note.** The ane-guide license was taken from a README badge. The LICENSE file was not verified, so no text or figures from it may be copied into QCore code or docs. Ideas only. The ANE power and thermal chapters were unread, so no recommendation here rests on them.

**Status:** Research proposal — read-only. No source changes, no new modules, no dependencies installed.
**Date:** 2026-12-05
**Repo state observed:** `github.com/ahmedqassimtv-commits/qassimz-core`, main @ `72dae569b0bbd73b423ac78418bbe8c16954144d`
**Companion docs:** QCORE_ANE_RESEARCH_ADAPTATION.md, QCORE_PERFORMANCE_ARCHITECTURE.md, QCORE_EXECUTION_GRAPH_PROPOSAL.md, QCORE_MEMORY_ARCHITECTURE.md, QCORE_PERFORMANCE_BENCHMARK_PLAN.md

Claim labels: **[QCore-measured]** / **[QCore-pending]** / **[Ref-ANE-measured]** / **[Ref-ANE-decompile]** / **[Theory]** / **[Observation-QCore]** / **[Proposal]**.

**Number hierarchy (applies to every figure in this document).** Our own numbers are the base. [QCore-measured] is what QCore measured itself, on QCore hardware, with the benchmark named, and it is what every statement here stands on; no QCore measurement exists yet. Where a figure is needed before we have one, the text says [QCore-pending] and names the measurement that will produce it, and a borrowed figure never fills that gap. Figures from the Apple ANE research are quoted only as [Ref-ANE-measured] or [Ref-ANE-decompile], attributed to their source, as an external reference from a different project: never a QCore measurement, never a QCore target, never a gate.

---

## 1. What the ANE cost model actually is

**[Ref-ANE-measured]** The ANE compiler's cost model is **ordinal**, not precise: tuned, it lands within roughly **±17%** of measured time; a generic version sits near **~31% median error**. That accuracy is deliberately *good enough*, because the model's job is not to predict latency — it is to **rank placements**: CPU vs GPU vs ANE for each subgraph. The ranking pipeline:

1. **Cycle count per op** — estimate the op's cost on each candidate engine.
2. **Roofline check** — arithmetic intensity vs each engine's ridge point (**[Ref-ANE-measured]** ~141 FLOP/byte for the ANE) to see whether the op would be compute-bound or memory-bound there.
3. **Dispatch floor** — **[Ref-ANE-measured]** anything fused small enough to beat the 0.23 ms dispatch floor stays off the engine regardless of roofline, because the fixed overhead swamps the saving.

Every figure in that pipeline (about +/-17%, about 31%, about 141 FLOP/byte, 0.23 ms) is [Ref-ANE-measured]: another project's engine, quoted as evidence that an imprecise model can still rank correctly. None is a QCore number and none is a QCore target. QCore's own three inputs are [QCore-pending]: per-handler cost from B3, the wait-bound versus compute-bound split from the same probe data, and the handoff floor from B2 in QCORE_PERFORMANCE_BENCHMARK_PLAN.md.

**[Theory]** The generalizable principle: **a cost model exists to make placement decisions under uncertainty, and it is allowed to be imprecise as long as it ranks correctly.** Three inputs, in order: per-op cost, a roofline bound, a fixed-overhead floor. None of these requires exotic hardware — they require measurements of *your own* system.

---

## 2. What QCore has today

**[Observation-QCore]** QCore has no scheduler and no cost model, because it has no placement decisions: everything runs on the pump thread (handlers, IPC decode, diagnostics tick) or inside storage lookups, all on CPU, single process. The only existing "admission control" mechanisms are:

- The IPC per-channel token-bucket rate limit (10000 frames/s) — throughput admission.
- The 256 MiB storage LRU quota — memory admission.
- The 512 MiB memory warning — a monitoring tripwire, not admission.

**[Observation-QCore]** The pump-thread ownership contract (`docs/IPC_THREADING_CONTRACT.md`) is, in effect, QCore's current scheduling policy: *everything on one thread, handlers must be cheap.* Phase 06 will add workers, which creates the first real placement decision: **pump thread vs worker.**

---

## 3. Proposals

### 3.1 Feature: A roofline-style placement rule for pump-thread vs worker (a later study and decision; not usable or applied in Phase 06)

**Original research concept:** The three-step ANE placement pipeline (cycle count → roofline → dispatch floor).

**Actual ANE implementation:** Compiler-internal cost tables + per-engine roofline parameters + measured dispatch overhead.

**Generalizable principle:** Placement = compare the cost of doing work here vs there, including the *fixed cost of moving it*. Offloading has a floor exactly like dispatching does.

**QASSIMZ target module:** `qcore-host` (decision point), fed by `qcore-diagnostics` (measurements).

**Windows implementation option:** **[Proposal]** A decision rule, not a subsystem — documented in the host's threading docs next to the existing contract:

For each handler class, measured data (from the instrumentation proposal) answers:

1. **Handler cost** — median and p95 duration on the pump thread.
2. **Roofline analog** — is the handler CPU-bound (decode, parse, hash) or wait-bound (storage I/O)? Wait-bound work never belongs on the pump thread regardless of duration.
3. **Offload floor** — the measured cost of the handoff itself (queue push + wake + context switch; the "tens of microseconds" expectation is [Theory], [QCore-pending] until B2 measures it, and it is not used as a number anywhere in this document). Handlers cheaper than roughly the handoff cost stay inline — the same logic as **[Ref-ANE-measured]** the 0.23 ms dispatch floor keeping tiny ops off the ANE.

Rule (for the later study, not applied in Phase 06): **a handler becomes a candidate to move to a worker when its p95 exceeds the responsiveness budget (~2 ms, per the performance architecture doc), its duration exceeds the measured handoff cost by enough to matter, and there is evidence the move improves host responsiveness.** A single call over 2 ms emits a diagnostic event only. Otherwise the handler stays inline under the existing contract. Handler-duration rule (two different things): one handler call over ~2 ms may emit a diagnostic event only. Deciding that a handler is a candidate to move to a worker needs all three of: a statistical distribution (for example p95 over many calls), a measured handoff cost, and evidence that moving it improves host responsiveness. **[Observation-QCore]** IPC decode is the known first candidate (flagged by the Dec 5 research).

**Expected benefits:** After Phase 06, a later approved step gets a written, measurement-fed placement policy instead of case-by-case judgment; the pump-thread contract survives as the default placement, not a casualty of the new workers.

**Risks:** Over-eager offloading turning cheap handlers into handoff overhead — the floor check exists precisely to prevent this. Thresholds tuned on guesses — all inputs come from probes.

**Dependencies:** Instrumentation + responsiveness-budget probe (performance architecture doc).

**Compatibility:** Extends `IPC_THREADING_CONTRACT.md` with a placement policy; does not change the contract itself.

**Benchmark design:** Micro-benchmark the handoff (ping-pong through the worker queue, report median/p95 round trip); synthetic handlers straddling the threshold; verify the rule's decisions match measured optimum.

**Acceptance criteria:** Documented rule with measured inputs; handlers below the floor demonstrably run faster inline; handlers above the budget demonstrably improve host responsiveness when moved.

### 3.2 Feature: Memory-budget admission (idea, parked until attribution exists)

**Original research concept:** **[Ref-ANE-measured]** The ANE compiler refuses or re-plans graphs whose working set cannot fit ~2 MB on-chip; admission is decided against a *memory budget* before execution.

**Generalizable principle:** A system with a memory budget should be able to refuse or degrade work at the door, not just warn after the fact.

**QASSIMZ target module:** `qcore-host` (admission point), informed by `qcore-diagnostics` attribution.

**Windows implementation option:** **[Proposal]** Parked idea, deliberately not scheduled: once per-subsystem attribution (memory architecture doc §3.1) exists, consider letting subsystems declare budgets (storage already has one: 256 MiB) and letting the host shed or refuse load classes when a budget is exceeded — e.g., throttling an IPC channel's large-frame traffic before the 512 MiB process warning trips. Today the only post-warning behavior is the event itself.

**Expected benefits:** Graceful degradation instead of cliff-edge behavior under memory pressure.

**Risks:** Premature admission logic rejecting useful work — hence parked until attribution data shows real pressure patterns.

**Dependencies:** Attribution (memory doc), real pressure data.

**Compatibility:** Would be additive policy; current warning behavior unchanged.

**Benchmark design:** When un-parked: synthetic pressure per subsystem; verify shed/refuse decisions track the budget.

**Acceptance criteria:** Process stays under budget under synthetic pressure without killing legitimate work.

### 3.3 Explicitly rejected for now

- **[Proposal]** No generic task scheduler, no priority inheritance machinery, no work-stealing pool. One documented placement rule covers the one real placement decision Phase 06 creates.
- **[Proposal]** No CPU-vs-GPU-vs-NPU cost tables. QCore has one backend (CPU). If a measured workload ever justifies a second backend, this document's three-input structure (cost, roofline, floor) is the template to instantiate then — with QCore's own measured numbers, never ANE constants.
- **[Proposal]** No attempt at a precise latency predictor. **[Ref-ANE-measured]** Even Apple's tuned model is ±17%; the ordinal-ranking insight is that it doesn't need to be better.

---

## 4. Sequencing

| Order | Item | Gate |
|---|---|---|
| 1 | Handoff-cost micro-benchmark | Phase 06 complete, owner approval, instrumentation landed |
| 2 | Placement rule studied and decided as a later step. Not usable or applied in Phase 06. | Phase 06 complete, owner approval, measured handler costs exist |
| 3 | Memory-budget admission (parked) | Attribution data shows real pressure patterns |

---

## 5. Unverified items

- Actual handoff cost on the target hardware class is unmeasured; the "tens of microseconds" expectation is theory-level and must be replaced by the micro-benchmark.
- The ANE guide's cost-model chapter was read at summary level; the ±17%/~31% figures are from the measured results as reported there.
