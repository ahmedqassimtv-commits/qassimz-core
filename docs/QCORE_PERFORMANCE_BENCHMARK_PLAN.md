# QCore Performance Benchmark Plan

> **RESTRICTION (applies to this whole document).** No measurements, performance changes, dependencies, or host/IPC modifications before Phase 06 is complete and the owner approves a separate step afterwards. Phase 06 is host integration (storage, IPC, worker, security wiring) and gets no instrumentation, probes, placement rules, or performance changes. Everything below that mentions measuring, probing, offloading, allocators, or benchmarks is a proposal for that later, separately approved step only.
>
> **Source note.** The ane-guide license was taken from a README badge. The LICENSE file was not verified, so no text or figures from it may be copied into QCore code or docs. Ideas only. The ANE power and thermal chapters were unread, so no recommendation here rests on them.

**Status:** Research proposal — read-only. No source changes, no new modules, no dependencies installed.
**Date:** 2026-12-05
**Repo state observed:** `github.com/ahmedqassimtv-commits/qassimz-core`, main @ `72dae569b0bbd73b423ac78418bbe8c16954144d`
**Companion docs:** QCORE_ANE_RESEARCH_ADAPTATION.md, QCORE_PERFORMANCE_ARCHITECTURE.md, QCORE_EXECUTION_GRAPH_PROPOSAL.md, QCORE_MEMORY_ARCHITECTURE.md, QCORE_SCHEDULING_AND_COST_MODEL.md

Claim labels: **[QCore-measured]** / **[QCore-pending]** / **[Ref-ANE-measured]** / **[Ref-ANE-decompile]** / **[Theory]** / **[Observation-QCore]** / **[Proposal]**.

**Number hierarchy (applies to every figure in this document).** Our own numbers are the base. [QCore-measured] is what QCore measured itself, on QCore hardware, with the benchmark named, and it is what every statement here stands on; no QCore measurement exists yet. Where a figure is needed before we have one, the text says [QCore-pending] and names the measurement that will produce it, and a borrowed figure never fills that gap. Figures from the Apple ANE research are quoted only as [Ref-ANE-measured] or [Ref-ANE-decompile], attributed to their source, as an external reference from a different project: never a QCore measurement, never a QCore target, never a gate.

---

## 1. Why this plan exists

Every other proposal in this set is gated on measurements that do not yet exist: pump-thread handler costs, IPC handoff cost, allocator behavior, storage cache performance. **[Observation-QCore]** QCore has no benchmark harness, no baselines, and no regression gates. The upstream ANE research demonstrates the value of disciplined measurement — its headline findings (0.23 ms dispatch floor, roofline ridge, fusion amortization) are all artifacts of a careful methodology **[Ref-ANE-measured]** — and the brief asks for exactly that discipline: measured baseline, defined workload, hardware profile, CPU comparison, memory/transfer/latency/throughput coverage, correctness, regression.

Every gate value in this plan (the 1% probe overhead, the ~2 ms budget, the 5% allocator margin, the 3x noise threshold) is a [Proposal] and is [QCore-pending] until the suite itself produces a baseline. The Apple figures named in this plan are [Ref-ANE-*] external references used as methodology examples only; no gate, target or result in QCore is ever expressed as one of them.

---

## 2. Methodology rules (the contract every benchmark obeys)

**[Proposal]** These rules come first; no benchmark counts unless it follows them.

1. **Baseline before change.** Every measurement exists in two forms: `main` unmodified, and the variant under test, on the same machine, same build settings, same day.
2. **Defined workload.** Each benchmark names its synthetic workload precisely enough to re-create: message sizes, rates, cache key distributions, handler durations. Workloads model QCore's real traffic classes (IPC frames, storage cache churn, diagnostics ticks), not generic stress tests.
3. **Hardware profile recorded.** Every run logs CPU model, core count, RAM, OS build, power plan, and compiler version into the results file. A number without its hardware profile is not a result.
4. **CPU is the comparison.** The baseline backend is CPU on the default allocator. Any variant (mimalloc, offload-to-worker, future anything) is compared against that, not against external hardware numbers.
5. **Four metric families, always together:** latency (median, p95, p99), throughput, memory (working set, peak, per-subsystem once attribution lands), and transfer (bytes moved per operation, where applicable — e.g., IPC frame copies).
6. **Correctness gates performance.** A variant that fails any existing test or a benchmark's own validation does not get its numbers reported as success, however fast it is.
7. **ANE numbers are never targets.** They appear in docs only to explain *why* a methodology exists. No QCore gate references them.
8. **Statistics.** Minimum 30 iterations per measurement after warmup; report median and p95, not means; a change smaller than run-to-run noise is not a change. **p99 needs far more samples:** report p99 as a gate or result only with at least 1,000 samples per measurement (about 10 samples above the 99th percentile). With fewer samples, p99 is labeled "indicative" and cannot gate anything. 30 iterations is not enough for p99.
9. **Primary metric pre-declared.** Before any benchmark runs, its primary metric is written down in the plan or the results file header, including for B6 (the allocator A/B 5% gate). It cannot be chosen or changed after results are seen. Other metrics are secondary and cannot rescue a failed primary.
10. **Timing.** No benchmark, stand-in, or measurement runs before Phase 06 is complete and the owner approves a separate step afterwards.

---

## 3. The benchmark suite

**[Proposal]** Ordered by dependency. B1 and B2 need only the instrumentation proposal (performance architecture doc §3.1); later benchmarks assume earlier ones exist.

### B1 — Probe overhead
- **Question:** what does the instrumentation itself cost?
- **Workload:** tight loop of 1M probe enter/exit pairs; no-op body.
- **Primary metric (pre-declared):** median added latency per probe pair. Secondary: probed vs QPC-only vs Tracy-flag build comparison.
- **Gate:** probe overhead < 1% on representative workloads measured in B3–B5. If it isn't, the probes get cheaper before anything else proceeds.

### B2 — Handoff cost (the "dispatch floor" of QCore)
- **Question:** what does it cost to move one unit of work from pump thread to a worker and back?
- **Workload:** ping-pong of empty and 4 KiB payloads through the real Phase 06 worker and its real handoff mechanism. No stand-in before Phase 06. Wait for the real worker, then measure the real handoff mechanism.
- **Primary metric (pre-declared):** p95 round-trip latency for the 4 KiB payload. Secondary: median, scaling under 1..4 workers. p99 is indicative unless sample count meets rule 8.
- **Why first:** this number is the floor in the scheduling doc's placement rule. QCore's own value is [QCore-pending] until B2 runs; the ANE's 0.23 ms dispatch floor is [Ref-ANE-measured] and appears only as an analogy for the role the number plays, never as its value.

### B3 — Pump-thread handler profile
- **Question:** what do real handler classes cost, and which exceed the ~2 ms responsiveness budget?
- **Workload:** synthetic handlers at fixed durations (0.1 / 0.5 / 1 / 2 / 5 / 20 ms) plus recorded real traffic replay (once Phase 06 integration exists).
- **Primary metric (pre-declared):** p95 per-handler latency, plus detected-vs-actual over-budget events for validating the budget probe. Secondary: host responsiveness (input-to-ack latency under load). Note: a single call over ~2 ms may emit a diagnostic event only. Deciding a handler is a candidate to move to a worker needs a distribution (e.g. p95), measured handoff cost (B2), and evidence that moving it improves host responsiveness.
- **Gate:** budget probe catches ≥ threshold handlers with zero false positives on sub-threshold synthetics.

### B4 — Storage cache
- **Question:** hit latency, miss cost, eviction behavior at the 256 MiB quota.
- **Workload:** key distributions — uniform random, Zipfian (models real reuse), and scan (pathological); working sets at 50%, 100%, 150% of quota.
- **Primary metric (pre-declared):** p95 hit latency at each key distribution. Secondary: miss latency, throughput, eviction rate, memory during scan workload (does the LRU hold its bound?).
- **Correctness:** every fetched entry verifies against its SHA-256 key.

### B5 — IPC channel
- **Question:** sustained and burst behavior under the 10000 fps token bucket; decode cost on the pump thread (the flagged item from the Dec 5 research).
- **Workload:** frame sizes 64 B / 4 KiB / 64 KiB / 1 MiB; rates at 10%, 50%, 100% of the bucket; burst-then-idle patterns.
- **Primary metric (pre-declared):** p95 per-frame decode+handle latency. Secondary: throughput, drop/throttle events, pump-thread occupancy share.
- **Feeds:** the placement rule (scheduling doc) and the attribution counters (memory doc).

### B6 — Allocator A/B (only after B1–B5 establish the baseline suite)
- **Question:** does mimalloc (behind its build flag) beat the default allocator on QCore's own suite?
- **Workload:** the full B2–B5 suite, default vs mimalloc build, same machine.
- **Primary metric (pre-declared, fixed before the first run): p95 latency of B5 per-frame decode+handle, and no B2-B5 primary metric may regress.** Declare any change to this choice before running, never after.
- **Gate (pre-agreed):** adopt only on ≥5% improvement in that primary metric with no correctness failure and no footprint regression beyond noise. Otherwise flag stays off.

---

## 4. Harness and CI regression

**[Proposal]**

- **Harness:** a small benchmark runner inside the repo's existing test infrastructure, driving the synthetic workloads above and emitting JSON results (hardware profile + metrics + git commit). The Tracy-flag build (performance architecture doc) provides flame graphs for investigation; the runner itself needs no Tracy.
- **Tracy-based deep dives:** when a benchmark regresses, the Tracy build of the same workload is the investigation tool — capture, compare timelines, fix, re-run. Tracy is for diagnosis, not for gating.
- **Regression gates:** B2–B5 run in CI (or on a designated machine, given hardware-profile sensitivity) on each merge to `main`. A gate trips when a primary metric regresses beyond a threshold set from observed noise (start: 3× the measured run-to-run standard deviation, revisited after a month of data).
- **Result history:** results files committed to a `benchmarks/results/` directory (or equivalent) so trends are visible without rerunning history.
- **No CI dependency on Apple-anything, no external services, no network.** The suite is self-contained, matching the repo's no-external-dependencies posture.

---

## 5. What this plan deliberately does not do

- **[Proposal]** No GPU/NPU benchmark scaffolding. There is no measured workload justifying a second backend; if one ever appears, the scheduling doc's three-input model says what to measure then.
- **[Proposal]** No comparison against published ANE/GPU numbers in any gate.
- **[Proposal]** No benchmark of features that don't exist (execution graph, memory admission) — each carries its own benchmark design in its own doc, activated only if its measured trigger fires.
- **[Proposal]** No changes to Phase 06 or the security follow-ups (Issues #33/#34/#35); B2 does not use a stand-in. It waits for the real Phase 06 worker and measures the real handoff mechanism.

---

## 6. Sequencing

| Order | Item | Depends on |
|---|---|---|
| 0 | Phase 06 completes; owner approves a separate step | — |
| 1 | Instrumentation probe API | 0 |
| 2 | B1 probe overhead, B2 handoff cost | 1 |
| 3 | B3 handler profile + budget-probe validation | 1, 2 |
| 4 | B4 storage, B5 IPC | 1 |
| 5 | CI regression gates + result history | 2–4 |
| 6 | B6 allocator A/B | full suite + baseline history |

---

## 7. Unverified items

- No benchmarks were run for this proposal; every number about QCore in the companion docs is a structural observation, not a measurement. That is the gap this plan closes.
- CI capacity/hardware availability for running gates is unknown to this study; the plan works on one designated dev machine if CI is unavailable, at the cost of hardware-profile coverage.
- Tracy's BSD-3 license and suitability were established in the earlier (Dec 5) research and carried forward; its integration ergonomics on QCore's build are unverified until the flag exists.
