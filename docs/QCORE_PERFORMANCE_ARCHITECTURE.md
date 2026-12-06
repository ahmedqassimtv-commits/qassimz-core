# QCore Performance Architecture Proposal

> **RESTRICTION (applies to this whole document).** No measurements, performance changes, dependencies, or host/IPC modifications before Phase 06 is complete and the owner approves a separate step afterwards. Phase 06 is host integration (storage, IPC, worker, security wiring) and gets no instrumentation, probes, placement rules, or performance changes. Everything below that mentions measuring, probing, offloading, allocators, or benchmarks is a proposal for that later, separately approved step only.
>
> **Source note.** The ane-guide license was taken from a README badge. The LICENSE file was not verified, so no text or figures from it may be copied into QCore code or docs. Ideas only. The ANE power and thermal chapters were unread, so no recommendation here rests on them.

**Status:** Research proposal — read-only. No source changes, no new modules, no dependencies installed.
**Date:** 2026-12-05
**Repo state observed:** `github.com/ahmedqassimtv-commits/qassimz-core`, main @ `72dae569b0bbd73b423ac78418bbe8c16954144d`
**Companion docs:** QCORE_ANE_RESEARCH_ADAPTATION.md (source study + 7 ranked recommendations), QCORE_EXECUTION_GRAPH_PROPOSAL.md, QCORE_MEMORY_ARCHITECTURE.md, QCORE_SCHEDULING_AND_COST_MODEL.md, QCORE_PERFORMANCE_BENCHMARK_PLAN.md

---

## 0. How to read this document

Every claim carries a label:

- **[QCore-measured]** — numbers QCore measured itself, on QCore hardware, with the benchmark named. The base of every statement in this document. None exists yet.
- **[QCore-pending]** — a number QCore has not measured yet; the text names the measurement that will produce it and never fills the gap with a borrowed figure.
- **[Ref-ANE-measured]** — numbers measured on real Apple Neural Engine hardware by the upstream research (ane-guide, arXiv:2606.22283). An external reference from a different project.
- **[Ref-ANE-decompile]** — facts recovered by decompiling Apple's private frameworks. External reference, weaker evidence than measured.
- **[Theory]** — general performance-engineering reasoning.
- **[Observation-QCore]** — facts read from the QCore repo at the commit above.
- **[Proposal]** — what this document recommends for QCore.

Number hierarchy. Our own numbers are the base: [QCore-measured] is what QCore measured, and no QCore measurement exists yet, so every QCore figure in this document is [QCore-pending] with the benchmark that will produce it named. Apple ANE numbers are **context only**, quoted as [Ref-ANE-*] external references with their source. They are never performance targets or measurements for QCore. QCore is a Windows process-hosting engine, not an NPU; the comparison exists to import architectural *principles*, not hardware expectations.

---

## 1. Where QCore stands today

**[Observation-QCore]** QCore has 8 engine modules: `qcore-base`, `qcore-logging`, `qcore-diagnostics`, `qcore-host`, `qcore-ipc`, `qcore-json`, `qcore-security`, `qcore-storage`. There is no `qcore-runtime`, no `qcore-compute`, no `qcore-graphics`, no task graph, no thread pool, no scheduler, no buffer pool, and no GPU code anywhere in the tree.

What already exists for performance work:

- `qcore-diagnostics` — diagnostic infrastructure (crash reports embed a `memory_snapshot`).
- `qcore-logging` — includes `memory_monitor.hpp` (`memory_snapshot{working_set, private_bytes, peak_working_set}` via PSAPI on Windows, `/proc` elsewhere).
- `qcore-host` — samples `sample_diagnostics()` every 5 s on a `WM_TIMER` **on the UI/pump thread**; fires `host.event.memory_warning` at a default 512 MiB threshold; 15 s teardown watchdog.
- `qcore-ipc` — pump-thread ownership contract (`docs/IPC_THREADING_CONTRACT.md`); handlers run inline on the pump thread; per-channel token-bucket rate limit of 10000 frames/s. **IPC decode currently runs on the pump thread.**
- `qcore-storage` — 256 MiB LRU cache with SHA-256 keys.

**[Observation-QCore]** What is missing for a performance architecture: no per-operation timing, no counters, no way to know which pump-thread handler is slow, no baseline numbers for any workload.

**The single most important fact about QCore performance today is that nothing is measured.** Every architectural decision below follows from that.

---

## 2. The ANE lesson that transfers: measure first, architect second

The upstream ANE research is a measurement project before it is anything else. Its most quoted findings are all measurements:

- **[Ref-ANE-measured]** A dispatch to the ANE has a floor of **0.23 ms**; a tiny dispatch costs ~190 µs of wall time of which ~98% is overhead. The engine only pays off when enough work is fused into one dispatch (32 fused layers amortize 222 µs of setup to 6.3 µs/op).
- **[Ref-ANE-measured]** The chip roofs at ~12 TFLOP/s fp16 with ~85 GB/s DRAM, giving a ridge point near ~141 FLOP/byte — below that arithmetic intensity you are memory-bound and more compute does nothing.
- **[Ref-ANE-measured]** A working set over ~2 MB spills off-chip and the roofline collapses.

The generalizable principle **[Theory]**: **a fast subsystem is the product of knowing its floor, its roof, and its working-set limit — measured on your own hardware, in your own process.** Apple's compiler wins because it *knows* the 0.23 ms floor and refuses to dispatch small work. QCore has no equivalent knowledge about itself yet.

The QCore equivalents of those three numbers are all [QCore-pending], and each names its source: the handoff floor from B2 in QCORE_PERFORMANCE_BENCHMARK_PLAN.md, the roofline inputs from B4 and B5, and the working-set behaviour from the probe data in 3.1. No QCore threshold in this document rests on an Apple figure, and every threshold here is a [Proposal] waiting for that baseline.

The principle that does **not** transfer **[Theory]**: "specialized hardware wins." QCore runs on commodity Windows machines. No proposal here assumes a GPU, an NPU, or any accelerator benefits any QCore workload. CPU, measured, is the baseline and may stay the only backend.

---

## 3. Proposed performance architecture

### 3.1 Feature: Instrumentation layer in `qcore-diagnostics` (the foundation; after Phase 06 and owner approval only)

**Timing:** No instrumentation or profiling before Phase 06 ends. This is a later step that needs the owner's separate approval.

**Original research concept:** Whole-engine telemetry is what made the ANE study possible. **[Ref-ANE-decompile]** On Apple silicon, whole-engine power telemetry is readable while per-task attribution is gated — the researchers still extracted per-dispatch cost by correlating timing around dispatch boundaries.

**Actual ANE implementation:** Fixed-function engine + driver timestamps + power rails, read through private IOKit gates.

**Generalizable principle:** You cannot optimize placement, fusion, or scheduling until each unit of work carries a measured cost. Instrumentation is not overhead to add later; it is the first subsystem.

**QASSIMZ target module:** `qcore-diagnostics` (extension, no new module).

**Windows implementation option:**

1. **[Proposal]** Add a lightweight timing/counter probe API to `qcore-diagnostics`: scoped timers (RAII), monotonic counters, and tagged events, writing to the existing diagnostics sink. Zero new dependencies — `QueryPerformanceCounter` on Windows.
2. **[Proposal]** First probe sites, in priority order:
   - Every pump-thread handler in `qcore-ipc` and `qcore-host` (duration per handler, per channel).
   - IPC decode (currently on the pump thread — flag from earlier research).
   - Storage cache hits/misses/evictions (the 256 MiB LRU already has natural counters to expose).
   - Memory snapshots (already sampled every 5 s — route through the same probe API so all diagnostics live in one stream).
3. **[Proposal]** **Tracy integration behind a build flag** (carried forward from earlier research, Dec 5): Tracy profiler, BSD-3 license, as an optional compile-time backend for the same probe API. Default builds keep the zero-dependency QPC path. Tracy gives flame graphs and per-thread timelines when a developer needs depth; nothing about Tracy is required at runtime.

**Expected benefits:** Any future performance claim ("X is slow", "Y regressed") becomes answerable from data in minutes. This is the precondition for every other proposal in this document set.

**Risks:** Probe overhead skewing the numbers it collects — mitigated by keeping probes nanosecond-clock reads plus atomic increments (well under 1 µs/site) and by the build-flag Tracy path being absent in release builds. Risk of instrumentation sprawl — mitigated by the single probe API rather than ad-hoc timers.

**Dependencies:** None new for the base path. Tracy (BSD-3) only under the flag, per the earlier research already reviewed.

**Compatibility:** No public API changes — `qcore-diagnostics` gains internal APIs; existing consumers (host sampling, crash reports) keep working unchanged.

**Benchmark design:** Measure probe overhead itself: tight loop of 1M enter/exit pairs, compare QPC-only build vs probed build. Acceptance is overhead < 1% on a no-op workload.

**Acceptance criteria:**
- Pump-thread handler durations are recorded and queryable per handler.
- Tracy builds and runs behind the flag; default build has no Tracy code linked.
- Crash report and memory-warning flows unchanged (existing tests pass).

### 3.2 Feature: Pump-thread responsiveness budget (after Phase 06 and owner approval only)

**Original research concept:** **[Ref-ANE-measured]** The 0.23 ms dispatch floor means the ANE driver *refuses* uneconomic work; the cost model gates placement before dispatch.

**Generalizable principle:** A thread that owns a message pump has a hard per-handler budget whether or not anyone enforces it — handlers that exceed it degrade the whole process's responsiveness. Enforcing the budget is cheaper than debugging the symptoms.

**QASSIMZ target module:** `qcore-host` (+ `qcore-ipc` handlers).

**Windows implementation option:** **[Proposal]** Carried forward from the Dec 5 research: a responsiveness-budget probe in `qcore-host` — one pump-thread handler call over ~2 ms may emit a diagnostic event only. The ~2 ms figure is a [Proposal] starting threshold, [QCore-pending] until B3 measures real handler durations; it is not a borrowed number and not a measured QCore value. It is not by itself a decision to move anything. Handler-duration rule (two different things): one handler call over ~2 ms may emit a diagnostic event only. Deciding that a handler is a candidate to move to a worker needs all three of: a statistical distribution (for example p95 over many calls), a measured handoff cost, and evidence that moving it improves host responsiveness. This is a *measurement* feature first (it needs 3.1 to exist); moving handlers is not Phase 06 scope. It is a later study and decision, after Phase 06 and owner approval. **[Observation-QCore]** The 5 s `WM_TIMER` diagnostic sampling and inline IPC handlers are the known residents of this thread; IPC decode is the first candidate the probe is expected to catch.

**Expected benefits:** Converts "the host feels laggy" into a ranked list of over-budget handlers.

**Risks:** A 2 ms threshold tuned by guesswork — mitigated by treating the first weeks of probe data as the tuning input, threshold adjustable in config.

**Dependencies:** §3.1 instrumentation.

**Compatibility:** Read-only addition; no contract changes to `IPC_THREADING_CONTRACT.md`.

**Benchmark design:** Synthetic handlers of known duration (0.5, 1, 2, 5, 20 ms) on the pump thread; verify detection boundaries.

**Acceptance criteria:** Every handler ≥ threshold appears in diagnostics with channel/handler identity; zero false positives on sub-threshold synthetic handlers.

### 3.3 What is deliberately NOT proposed

**[Proposal]** No `qcore-runtime`, `qcore-compute`, or `qcore-graphics` module. **[Observation-QCore]** The repo has none, and nothing measured justifies one. The ANE parallel would be "build the engine before measuring the workload" — the upstream research shows even *Apple's* engine is a net loss for unfused, small, or memory-bound work. Creating compute abstractions before a measured workload exists would be a speculative module, which the brief forbids and the evidence does not support.

**[Proposal]** No task scheduler or thread pool yet. One possible worker-offload need (IPC decode) is visible. Whether to offload it is a later study and decision, after Phase 06 and owner approval, based on measured distribution (p95), measured handoff cost, and evidence of better host responsiveness. It is not Phase 06 scope and not a scheduling subsystem.

**[Proposal]** No GPU/NPU assumptions anywhere. **[Theory]** Roofline thinking (§2) applies to pure CPU: every QCore operation still has an arithmetic-intensity character and a memory floor, and placement decisions stay CPU-only until a measured workload says otherwise.

---

## 4. Sequencing

| Order | Item | Module | Gate |
|---|---|---|---|
| 1 | (Phase 06, existing plan) IPC/worker/storage/security host integration. No instrumentation, profiling, probes or performance changes. | qcore-host | Owner's existing roadmap. This proposal queues behind it and preserves the three security follow-ups (Issues #33/#34/#35) |
| 2 | Owner approves a separate performance step | n/a | Phase 06 complete |
| 3 | Probe API + QPC counters | qcore-diagnostics | Row 2 |
| 4 | Pump-thread probe sites + Tracy flag | qcore-diagnostics/host | §3.1 |
| 5 | Responsiveness-budget reporting, then IPC decode offload study and decision | qcore-host | §3.1 + measured data |

Everything after row 3 depends on measured data. That dependency is the architecture.

---

## 5. Unverified items

- Power/thermal chapters of the ANE guide were not read; if a future workload ever justifies accelerator research, those chapters become required reading first.
- Not every `.cpp` in the repo was read; conclusions rest on the public headers, module layout, docs, and issue tracker.
- No benchmarks were run — there is no harness yet; that is exactly proposal §3.1 and the companion benchmark plan.
