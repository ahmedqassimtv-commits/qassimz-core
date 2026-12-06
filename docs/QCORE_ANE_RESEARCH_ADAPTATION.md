# QCORE ANE Research Adaptation

> **RESTRICTION (applies to this whole document).** No measurements, performance changes, dependencies, or host/IPC modifications before Phase 06 is complete and the owner approves a separate step afterwards. Phase 06 is host integration (storage, IPC, worker, security wiring) and gets no instrumentation, probes, placement rules, or performance changes. Everything below that mentions measuring, probing, offloading, allocators, or benchmarks is a proposal for that later, separately approved step only.
>
> **Source note.** The ane-guide license was taken from a README badge. The LICENSE file was not verified, so no text or figures from it may be copied into QCore code or docs. Ideas only. The ANE power and thermal chapters were unread, so no recommendation here rests on them.

Status: research proposal only. Nothing here is implemented. Nothing in the repo was modified.
Date: 2026-12-05. Repo state read: `ahmedqassimtv-commits/qassimz-core` main at `72dae569b0bbd73b423ac78418bbe8c16954144d`.

## 1. Purpose and boundary

This study asks one question: which performance engineering ideas from the Apple Neural Engine (ANE) research transfer to QASSIMZ Core as a general-purpose Windows desktop engine. It is not about adding AI features. It does not use Apple code, Apple private APIs, or Apple hardware constants.

Labels used in all six documents:

- **[QCore-measured]** a number QCore measured itself, on QCore hardware, with the benchmark named. This is the base every statement stands on. No QCore measurement exists yet, so this label appears nowhere in the documents today.
- **[QCore-pending]** a number QCore has not measured yet. The document names the measurement that will produce it, and a borrowed figure is never put in its place.
- **[Ref-ANE-measured]** a figure the ANE research (ane-guide, arXiv:2606.22283) says it measured on Apple silicon. An external reference from a different project: context and comparison only, never a QASSIMZ measurement or target.
- **[Ref-ANE-decompile]** derived by that research from decompiling Apple software. External reference, weaker evidence than measured.
- **[Theory]** a general model (for example the roofline model).
- **[Observation-QCore]** read directly from the QASSIMZ repo at the commit above.
- **[Proposal]** a suggestion. Needs a baseline before it is accepted.

Number hierarchy, stated once and applied in all six documents: our own numbers are the base, and the Apple figures sit beside them only as labelled external references. Where we have not measured yet, the text says pending and names the measurement rather than standing a borrowed figure in the gap.

## 2. Source identity and license check (required before any code reuse)

| Source | What it is | License (observed) | Verdict |
|---|---|---|---|
| github.com/123-code/Apple-Neural-Engine | FPGA/RTL replication of the M2 ANE arithmetic (Verilog, Python oracle, Tang Nano 20K board). Not a fork. 27 stars. | GitHub API `license: null`. No license file. | No license means all rights reserved. **No code reuse.** Ideas only. |
| github.com/jacob-pack/Apple-Neural-Engine | A **fork** of `maderix/ANE`. Training neural networks on the ANE through reverse-engineered private Apple APIs (Objective-C, C). 0 stars. | MIT (API shows MIT for the fork and its parent `maderix/ANE`). | **Not the same project as 123-code.** Different author lineage, different purpose. MIT would allow reuse, but its code is Apple-private-API code, which restriction 1 and 2 forbid. **No code reuse.** |
| github.com/sbryngelson/ane-guide, arXiv:2606.22283 | Reference manual and paper on ANE architecture, measured and decompiled. | README badge says CC BY 4.0 (text/docs). I did not open a LICENSE file. | README badge only; LICENSE file not verified. Cite ideas with attribution. **Copy no text or figures from it.** It is documentation, not code to copy. |

The two similarly named repositories are different projects. The brief asked to not assume they are identical. They are not.

Conclusion: this study takes **concepts only**, with citation. No source code from any of the four sources is proposed for reuse.

## 3. What the ANE research actually describes

The ANE is a fixed-function matrix accelerator. The guide (Bryngelson, 2026) reverse-engineers it from measurement plus decompilation of private Apple software, and marks claims measured, decompile-derived, or predicted. The guide itself warns the private route is unsupported, version-fragile, not App Store safe, and not redistributable. That alone rules out depending on it.

The 123-code repo is narrower: it reproduces the M2 multiply-accumulate numerics (products rounded to a 2^-16 grid, 32-bit integer accumulator saturating at 32,768) and verifies an FPGA core against about 221k recorded results. That is hardware arithmetic work. It has no transferable engine architecture for a desktop runtime. The ~221k figure is that project's own verification count [Ref-ANE-measured], quoted as an external reference from another project; it is not a QCore measurement and nothing in QCore depends on it.

The transferable value is in the **system design ideas** the guide documents:

1. Compile once, dispatch many. Compile cost is kept out of the hot loop. [Decompile-ANE / Measured-ANE]
2. A fixed per-dispatch cost exists, so tiny work should be batched or fused. [Ref-ANE-measured]
3. A compiler-managed fast memory pool with a working-set threshold, where operands over the threshold are tiled and streamed. [Decompile-ANE, throughput step confirmed by byte counters]
4. Fusion of small neighbors (bias, activation) into the producing op, which removes round trips. [Ref-ANE-decompile]
5. Capability gates: "advertised" does not mean "runs". Count a feature only after compile-and-run succeeds. [Ref-ANE-measured]
6. Roofline model to place a workload as compute-bound or bandwidth-bound before building it. [Theory, applied by the guide]
7. Chaining a producer into its consumer in fast memory, and ring-buffer residency. [Ref-ANE-decompile]
8. Priority queues and preemption at task granularity. [Ref-ANE-decompile]
9. Telemetry: readable whole-engine counters versus gated per-task counters. [Ref-ANE-measured]
10. Trust boundary at the driver, with engine as shared timing oracle. [Ref-ANE-decompile]

## 4. Mapping of the 24 research topics

Verdict key: **Adopt-idea** (small, measurable), **Defer** (needs evidence first), **Reject** (does not fit Windows desktop or violates a restriction), **Exists** (QCore already has the base).

| # | Topic | ANE concept (short) | QCore reality | Verdict |
|---|---|---|---|---|
| 1 | Execution graph | Static graph the hardware walks; control flow fixed at compile time | No task graph exists. IPC router is request/response. | Defer. Small in-process task graph only if measured need. See EXECUTION_GRAPH doc. |
| 2 | Compiler pipeline | Fusion, legalization, schedule, memory layout | No compiler. Not applicable as is. | Adopt-idea as a pass pipeline over a task graph, only if a graph is built. |
| 3 | Graph fusion | Fuse bias/activation into producer | Only relevant to a graph | Defer |
| 4 | Graph legalization | Rewrite ops into what the target supports | Only relevant with multiple backends | Defer |
| 5 | Memory-aware scheduling | Close partition when peak live memory exceeds budget | No scheduler | Adopt-idea as memory-budget admission. See SCHEDULING doc. |
| 6 | Task descriptor partitioning | Carve graph into chunks under a memory budget | No tasks | Defer |
| 7 | Memory hierarchy | One on-chip pool, DRAM below | Windows has L1/L2/L3 and DRAM, not user-managed | Reject direct copy. Keep "know your working set" principle. |
| 8 | Working-set optimization | Largest operand fits fast pool or it streams | Applies to cache-friendly data layout | Adopt-idea (measure cache behavior first) |
| 9 | Buffer allocation | Compiler assigns allocation type per tensor | No pools yet. `std` allocator + RAII. | Adopt-idea as buffer pool, after allocator measurement |
| 10 | Buffer chaining/reuse | Output of op stays resident as input of next | Relevant to pipelines passing buffers | Adopt-idea (lifetime-tracked reuse) |
| 11 | Double buffering | Fill next tile while computing current | Relevant to I/O + compute overlap | Adopt-idea, only with a measured stall |
| 12 | Ring buffer scheduling | Command mailbox is a ring | IPC already has frames and pipes | Defer. moodycamel queue evaluation covers the need. |
| 13 | Bandwidth optimization | Weight compression cut bytes moved | Not a QCore concern now | Reject for core. Per-app. |
| 14 | Bank conflict avoidance | 64 banks, 16-byte granule, stride choice | Hardware specific. CPU cache has its own set-associativity effects. | Reject constants. Keep one principle: avoid power-of-two strides in hot arrays. |
| 15 | DMA/data movement | Explicit DMA between DRAM and pool | No DMA in user-mode desktop code. Closest: async file I/O, upload to GPU later. | Defer |
| 16 | Dynamic vs static compile | Static graph, compile once | Relevant to any future shader/pipeline cache | Defer. Cache with content hash is the portable idea. |
| 17 | CPU/accelerator overlap | Host prepares next operands while engine runs | Relevant to host UI thread vs worker | Adopt-idea (the 2 ms pump-thread budget) |
| 18 | Capability validation | Validator accepts is not proof it runs | Relevant to any hardware/feature probe | Adopt-idea: probe by running, not by flag |
| 19 | Hardware-specific optimization | Per-chip table of limits | Windows hardware is far more varied | Adopt-idea as a runtime capability registry, never as hard-coded constants |
| 20 | Roofline model | min(compute roof, intensity x bandwidth) | Applicable as an analysis tool | Adopt-idea in benchmark plan |
| 21 | Power/resource management | Throttle counters, clock residency | Windows power APIs exist | Defer. Observe only. |
| 22 | Worker isolation/recovery | One in flight, drop when program not running | QCore already has Job Objects, worker, recovery | Exists. Extend only after Phase 06 integration. |
| 23 | Telemetry/counters | Whole-engine readable, per-task gated | QCore has process memory + crash report only | Adopt-idea (Tracy, ETW later). Highest first value. |
| 24 | Security/isolation | Driver is trust boundary; shared engine leaks timing | QCore has qcore-security, identity binding on pipes | Exists. Add rule: no secret-dependent timing in shared pools. |

## 5. What already exists in QCore (read from the repo)

These are **[Observation-QCore]** items. The proposal must not duplicate them.

- `qcore-base`: `result<T>`, `error`, `resource.hpp` (`scope_exit`, `unique_resource`, `unique_handle`), `verify`, `path_text`, `config`, `version`, `build_info`.
- `qcore-logging`: logger plus `memory_monitor.hpp`. `qcore::memory_snapshot` holds `working_set_bytes`, `private_bytes`, `peak_working_set_bytes`. `current_process_memory()` uses PSAPI `GetProcessMemoryInfo` on Windows and `/proc/self/status` on Linux.
- `qcore-diagnostics`: crash capture (`SetUnhandledExceptionFilter`, `MiniDumpWriteDump`), fixed-buffer crash path with zero allocation in QCore code, `crash_report` includes a `memory_snapshot`, old dump pruning.
- `qcore-host`: Win32 window, WebView2, bridge, lifecycle, recovery. `host_options.memory_warning_bytes` defaults to 512 MiB. A 5 second `WM_TIMER` samples `sample_diagnostics()` (memory + uptime + renderer crash counts) **on the UI thread** and posts `host.event.memory_warning` to the web UI when the working set exceeds the threshold. Teardown has a 15 s watchdog.
- `qcore-ipc`: protocol, framing, auth, router, channel (rate limit 10000 frames/s token bucket, heartbeat, reconnect budget), Win32 named-pipe transport, Job Objects. `docs/IPC_THREADING_CONTRACT.md`: one pump thread owns channel, transport and router. Handlers run inline on it.
- `qcore-security`: process hardening, pipe client identity, DPAPI, credential store, Ed25519 signatures, Authenticode, `secret_buffer`.
- `qcore-storage`: atomic file, instance lock, recovery journal, settings, `cache` (quota 256 MiB, SHA-256 verified, LRU), SQLite wrapper.
- `qcore-json`, `apps/qassimz-host`, `apps/qassimz-ipc-worker`, `apps/qassimz-smoke`.

Not found in the repo: `qcore-runtime`, `qcore-graphics`, `qcore-compute`, any task graph, any thread pool or scheduler, any buffer pool, any GPU code, any latency or dispatch measurement.

Limit of this check: I read the directory listings of all eight engine modules and the headers and sources named above. I did not read every `.cpp` file. A grep-level absence claim is not proof for code I did not open.

## 6. Is the memory monitor enough, or is a memory subsystem justified?

Short answer: the monitor is enough for what it does. A separate memory-management subsystem is **not justified today**.

Why:

1. The monitor only reports process-level numbers. It does not manage anything, and it does not need to.
2. There is no measured evidence of an allocation problem. No profile exists of allocation count, fragmentation or allocator time.
3. The host does not yet run workloads that churn buffers. Storage and IPC wiring land in Phase 06.
4. A buffer pool built without a measured problem is a speculative module, which restriction 6 forbids.

What is missing and is cheap: a memory sample is taken on the UI thread every 5 s. Per-subsystem attribution (how much is IPC buffers, cache, WebView) does not exist. A small extension to diagnostics, not a new subsystem, would cover that. Details are in `QCORE_MEMORY_ARCHITECTURE.md`.

Decision rule proposed: build a memory subsystem only when a benchmark shows allocator time, fragmentation, or peak working set exceeding a budget for a defined workload, and a cheaper fix (mimalloc, reserve, reuse inside one module) did not close the gap.

## 7. Strongest recommendations (ranked)

1. **Measure first, after Phase 06.** Latency measurement in `qcore-host` comes only after Phase 06 is complete and the owner approves a separate step. Nothing is measured, probed or instrumented inside Phase 06. When approved, the 2 ms pump-thread budget from the earlier research is the working reference [Proposal]; its value stays [QCore-pending] until B3 in QCORE_PERFORMANCE_BENCHMARK_PLAN.md measures real handler durations, and Tracy (BSD-3) behind a build option, off by default, is the candidate tool. No measurement means no optimization claim is allowed.
2. **Moving work off the pump thread is a later study and decision, not Phase 06 scope.** IPC decode currently runs on the pump thread. After Phase 06 and owner approval, measure it before deciding anything. Handler-duration rule (two different things): one handler call over ~2 ms may emit a diagnostic event only. Deciding that a handler is a candidate to move to a worker needs all three of: a statistical distribution (for example p95 over many calls), a measured handoff cost, and evidence that moving it improves host responsiveness.
3. **Extend diagnostics, not memory (after Phase 06, after owner approval).** Timing and counter snapshots next to `diagnostics_snapshot`. Keep `memory_snapshot` as is.
4. **Evaluate mimalloc (MIT) as an allocator swap**, behind a flag, against the baseline. Lowest risk memory change.
5. **Evaluate moodycamel queue (BSD-2)** for worker handoff only if a measured contention or latency problem appears.
6. **Capability registry by probing**, not constants, when and only when a second backend exists. Not before.
7. **Do not build** qcore-compute, an accelerator abstraction, or a quantization path. No workload needs them.

## 8. Items for the owner to decide

- **Resolved by owner decision:** the latency probe does not go into Phase 06. It is a separate step after Phase 06 closes and only after the owner approves it. Phase 06 scope is unchanged.
- The three security follow-up tasks assigned to Phase 06 are preserved untouched. Open Issues #33, #34 and #35 (runtime revocation pieces) are listed in `docs/PHASE_05_SECURITY_AND_STORAGE.md` section 9 as deferred. Nothing here competes with them. Any new work must queue behind them.

## 9. What could not be verified

- I did not read the full ANE guide. I read chapters 2, 9, 21, 22, 24, 30 (partly), 32 (summary), 33, 18 (summary) and the paper abstract and introduction. Chapters on power and thermal (31), firmware (29) and per-chip tables were not read. Power and resource management (topic 21) is therefore covered only from the telemetry chapter.
- The guide's numbers are from M1 and M5 silicon. Even if transferable in form, no number carries to Windows.
- I could not confirm the ane-guide license from a LICENSE file, only from the README badge. No text or figures from the guide may be copied. Ideas only. The power and thermal chapters were unread, so no recommendation rests on them.
- I did not run any code, build, or benchmark. No QCore performance number appears in these documents because none was measured. Every QCore figure is therefore [QCore-pending], and QCORE_PERFORMANCE_BENCHMARK_PLAN.md names the benchmark that will produce it. The Apple figures quoted here are [Ref-ANE-*] external references and never stand in for a QCore number.

## 10. Sources

- https://github.com/123-code/Apple-Neural-Engine (README, GitHub API license field)
- https://github.com/jacob-pack/Apple-Neural-Engine (README, GitHub API license and fork parent `maderix/ANE`)
- https://github.com/sbryngelson/ane-guide and chapters under https://raw.githubusercontent.com/sbryngelson/ane-guide/main/ (SUMMARY.md, part-1-machine/02-execution-model.md, part-3-performance/09-roofline.md, part-6-silicon/21-memory-hierarchy.md, part-7-toolchain/22-compiler.md, part-7-toolchain/24-hal-gates.md, part-8-system-internals/30-csne-protocol.md, part-8-system-internals/33-telemetry.md, part-8-system-internals/32-security.md, part-5-practice/18-optimization-cost-model.md)
- https://arxiv.org/abs/2606.22283 and https://ane-guide.readthedocs.io/en/latest/
- Repo files: `engine/qcore-logging/include/qcore/memory_monitor.hpp`, `engine/qcore-host/include/qcore/host/host.hpp`, `engine/qcore-host/include/qcore/host/diagnostics.hpp`, `engine/qcore-host/src/host.cpp`, `engine/qcore-diagnostics/include/qcore/diagnostics.hpp`, `engine/qcore-ipc/include/qcore/ipc/channel.hpp`, `engine/qcore-storage/include/qcore/storage/cache.hpp`, `docs/IPC_THREADING_CONTRACT.md`, `docs/PHASE_05_SECURITY_AND_STORAGE.md`.
