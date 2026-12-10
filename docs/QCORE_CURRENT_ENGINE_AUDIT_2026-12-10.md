# QASSIMZ Core — Current Engine Readiness Audit

**Document type:** Read-only audit record; not a normative architecture decision.
**Audit date:** 2026-12-10
**Repository:** `ahmedqassimtv-commits/qassimz-core`
**Audited ref:** `main` at `52c90ac5272e68ef26ed269426e52718344e2c60`
**Scope:** Current accessible QASSIMZ Core repository, its public headers, module documentation, feature inventory, performance proposals, and CI evidence.
**Method:** GitHub repository inspection. No source was compiled locally, no test executable was run by the auditor, and no runtime media benchmark was performed. CI evidence is reported separately from direct execution.

## 1. Executive finding

QASSIMZ Core is a substantial, structured C++20 desktop foundation. It is **not yet a complete non-linear video-editing engine** and should not yet be represented as a Premiere-class engine.

The repository has real foundations for:
- Windows host, WebView2 shell, worker isolation, IPC, storage, diagnostics, and security.
- Still-image documents and image-format readers.
- Exact integer media time, frame descriptors, frame caching, decode scheduling, and a decoder interface.
- Audio sample/buffer descriptors, an f32 mix bus, and metering.
- Typed project properties, keyframe tracks, object references, undoable commands, and timeline interchange.
- CPU float32 colour grading and still-image output.
- Plugin ABI/registry foundations and text/font value-model foundations.

The critical video-editor runtime is still absent or partial:
- No real video container/codec decoder is wired into `qcore-video`.
- No playback clock or playback/presentation loop.
- No audio output device or end-to-end audio decode/playback path.
- No complete timeline execution/evaluation engine.
- No compositor/render graph that evaluates tracks, effects, transitions, and keyframes into frames.
- No complete video export/muxing pipeline.
- No GPU media/effect execution path.
- No verified end-to-end application workflow that imports video, edits it, plays it, saves it, reopens it, and exports it.

**Recommendation:** Do not build the full Premiere-style interface as though these capabilities already exist. Keep interface architecture and visual research moving, but connect each control only to a verified engine operation. Implement and test the missing runtime in dependency order.

## 2. Repository identity and related projects

### 2.1 Repositories accessible through the current GitHub connection

The installed repository list includes:
- `ahmedqassimtv-commits/qassimz-core` — the C++20 shared desktop foundation audited here.
- `ahmedqassimtv-commits/qassimz-vox-fx` — a Premiere Pro extension for Vox-style visual/audio effects, not the shared video engine.
- Other installed QASSIMZ repositories are unrelated to the core playback pipeline.

The private `qassimz-studio` repository is **not present in the currently connected repository installation**, so its source could not be inspected in this audit. A historical `QASSIMZ_MASTER_AUDIT.md` records that Studio work had been cancelled by an owner decision dated 2026-11-26; that historical record is not evidence of the current state of a repository that is not connected. Do not revive or modify it without confirming the current owner decision and connecting the repository.

### 2.2 Current core build identity

The root build identifies the project as version 0.3.0, C++20 by default, with an optional C++23 preset. The README reports 19 static libraries, four executables, and one Python package. The README's module inventory and root `CMakeLists.txt` are the current first references for modules actually included in the main build; older architecture inventories need to be reconciled against them.

## 3. Evidence-backed capability matrix

Status meanings:
- **Implemented foundation:** a real module/API exists and tests are listed, but this does not imply a complete editor workflow.
- **Partial:** some data structures or processing primitives exist; the complete runtime behavior is absent.
- **Missing:** no implementation was evidenced in the inspected main tree.
- **Unverified:** repository evidence is insufficient to claim successful operation in the target application or on end-user hardware.

| Subsystem | Current evidence | Readiness |
|---|---|---|
| Win32 host / WebView2 shell | `qcore-host`, `qassimz-host`, lifecycle, bridge, worker supervisor | Implemented foundation; owner-PC manual checks remain accepted open items |
| Worker isolation / IPC | Named Pipes, Job Objects, identity checks, bounded restart and worker verification | Implemented foundation; not a media-processing pipeline |
| Storage / security | Atomic files, settings, SQLite migrations, recovery journal, DPAPI/signature primitives | Implemented foundation |
| Still-image pipeline | `qcore-image` readers for multiple still/document formats, layered image model and pixel formats | Implemented for documented subsets; not video decode |
| Media time | Rational rates, integer ticks, timecode and frame descriptor | Implemented foundation |
| Video frame/cache/scheduler | Owning frame, bounded cache, ordered request scheduler, decode backend seam and driver | Partial; no real decoder or playback clock |
| Decoder backend | `make_reference_backend` fills frames with a frame-number-derived test pattern | Test/reference backend only; not a real media decoder |
| Audio | Sample formats, channel layouts, validated buffers/blocks, f32 mix bus and metering | Partial; no codec, device output, or synchronized playback |
| Timeline interchange | Sequences, video/audio tracks, clips, transitions, markers and integer tick positions | Data/interchange model only; not an interactive or executable timeline |
| Project model | Typed properties, keyframe tracks, object table with numeric/GUID references | Implemented foundation; not by itself a complete project runtime |
| Undo/redo | Command stack, command merging/macros and tested property/keyframe/clip-move operations | Implemented foundation |
| Project formats | Native `.qdproj` and multiple interchange formats; `.prproj` reader/writer | Partial; Premiere acceptance of generated `.prproj` is explicitly unverified |
| Colour | CPU float32 linear-light evaluator, documented controls/presets and still-image encoders | Implemented for still-image path; no GPU video grading path |
| Effects/plugins | QCore plugin ABI, registry, built-ins/sample plugin, metadata reader for AEX | Partial; not Adobe plugin ABI compatibility or a full video effects runtime |
| Text/fonts | Text style/glyph/run/line value types and font library components | Partial; text shaping/rendering integration is not evidenced as complete |
| Compositor/render graph | No end-to-end graph evaluating tracks, transforms, transitions, masks, and effects into presented frames was found | Missing |
| Playback | No presentation clock, playback surface, A/V sync loop, or complete seek/play/pause pipeline was found | Missing |
| Video export | No complete video encoder/muxer pipeline was found | Missing |
| GPU | No `qcore-gpu` backend in the current module inventory; colour evaluation is CPU float32 | Missing/deferred |
| ML / AI | `qcore-ml` remains planned/deferred in the architecture record | Missing/deferred |
| Premiere-style UI/workspaces | The host shell exists; complete editor panels/workspace manager and timeline UI are not evidenced in this core repository | Missing as a complete editor UI |

### 3.1 Important distinctions

1. A timeline interchange structure is not the same thing as a timeline engine. The former stores clips and tracks; the latter must evaluate edits over time, schedule media reads, apply effects, mix audio, and produce frames.
2. A decoder interface is not a decoder. The current reference backend deliberately returns synthetic frames.
3. An audio mix function is not audio playback. A working audio product path also needs decode, resampling/channel conversion as required, device output, clocking, underrun handling, and synchronization.
4. A `.prproj` round-trip test is not proof that Adobe Premiere opens the output. The repository's own professional-bar document explicitly says this external interoperability check has not been performed.
5. Passing unit tests proves the tested contracts, not real-time playback speed, GPU utilization, or visual parity.

## 4. Performance and test evidence

### 4.1 CI evidence at the audited main head

The latest discovered push CI run for the audited head is [run 48608077890](https://github.com/ahmedqassimtv-commits/qassimz-core/actions/runs/48608077890), with conclusion **success**. Its 17 listed jobs completed successfully, including Windows Debug/Release/ASan/C++23, Linux Debug/ASan, MSVC analysis, clang-tidy shards/coverage, crash test, production worker check, and unsigned-worker override.

The README reports:
- 1,119 tests for Linux Debug and Linux ASan.
- 1,531 tests for Windows Debug, Release, Release C++23, and MSVC analysis.
- 1,529 tests for Windows ASan (documented exclusions apply).

These are repository/CI-reported counts. This audit did not independently run the tests.

### 4.2 What CI does not establish

The successful CI run does not establish:
- Real MP4/MOV/MXF decode.
- Playback frame rate or dropped-frame behavior.
- Audio output latency or audio/video synchronization.
- GPU acceleration.
- Export throughput.
- Performance on the owner's GPU/CPU and media.
- Premiere opening a newly written `.prproj`.

### 4.3 Benchmark status

`docs/QCORE_PERFORMANCE_BENCHMARK_PLAN.md` states that no QCore measurement baseline exists yet and defines B1–B6 as a proposal. `experiments/performance/README.md` says B2/B4/B5 harnesses are intended to be built there, while B1/B3/B6 await instrumentation. No measured media playback or video-render benchmark was found.

Do not publish FPS, latency, throughput, or speedup claims until a reproducible workload, machine profile, correctness check, and measured result exist.

## 5. Documentation drift found

The following documents should be kept synchronized with the current main tree:

1. `docs/QCORE_LAYERS.md` still describes `qcore-fonts` and `qcore-audio` as branch-only work, while the current README and root CMake build include them.
2. `docs/FEATURES.md` explicitly pins its status inventory to commit `b8168db...`, not the audited head `52c90ac...`. It is a historical snapshot and must not be presented as the current main status without refresh.
3. `docs/ENGINE_CHANGE_REGISTER.md` describes its own inventory base at an earlier commit. It is a historical register; use the current source tree for present module membership and the register for the history of changes.
4. The `qcore-video` reference backend is intentionally synthetic. Documentation and UI must never label it as real video decoding or use it for performance claims.
5. `qcore-interchange` and `qcore-project` provide useful but distinct model surfaces. A canonical editing-document ownership/migration contract remains necessary before building a full UI against both.

These are documentation/architecture alignment findings, not evidence that the existing tested foundation is broken.

## 6. Recommended implementation order

The following is a proposed execution order, not a claim that the work has already been approved or implemented.

### Gate 0 — Freeze and map the current contracts
- Reconcile `QCORE_LAYERS.md`, `FEATURES.md`, `ENGINE_API.md`, and the current module list.
- Name the canonical in-memory editing project/document model.
- Define the ownership boundary between interchange parsing and the editable project model.
- Define UI-facing engine commands/events without coupling UI code to internal implementation classes.

### Gate 1 — Real media decode
- Resolve the owner decision recorded in ORDER 65 Stage G: whether FFmpeg 5.5 may be dynamically linked under the proposed LGPL configuration, or choose another licensed codec route.
- Implement one real video importer/decoder behind the existing `qcore-video` backend seam.
- Add real sample fixtures with provenance and hashes; include corrupt/truncated input tests.
- Verify timestamps, seeking, frame ordering, pixel format, colour metadata, cancellation, and resource limits.
- Do not call the system production-ready after only one codec; report the exact format/profile coverage.

### Gate 2 — Playback and presentation
- Add a monotonic media clock and explicit play/pause/seek/stop state machine.
- Add bounded prefetch and decode scheduling driven by playback deadlines.
- Add a presentation surface and frame handoff contract.
- Add audio clock master/slave policy and A/V synchronization.
- Test underruns, late frames, seeking under load, pause/resume, end-of-stream, and device loss.

### Gate 3 — Executable timeline and render graph
- Define clip/track/sequence evaluation at an exact integer tick.
- Implement source-time mapping, trims, speed changes, track compositing, transforms, opacity, transitions, keyframe interpolation, and effect ordering.
- Add deterministic render-graph tests with known expected frames.
- Keep the interchange model as an import/export boundary; avoid maintaining two competing edit-state authorities.

### Gate 4 — Audio runtime
- Add real audio decoding and device output.
- Add resampling/channel mapping as needed, track routing, gain/pan, mute/solo, automation, and effect processing.
- Add loopback/latency tests and A/V sync tests.

### Gate 5 — Project persistence and recovery
- Save/reopen the canonical editing document, media references, sequence settings, effects, keyframes, markers, workspace-independent project state, and recovery metadata.
- Test interrupted writes, version migration, missing media, relinking, and round-trip invariants.
- Separately test generated `.prproj` files in an authorized Premiere installation before claiming interoperability.

### Gate 6 — Export
- Implement video encoding/muxing and audio muxing through a licensed backend.
- Add export profiles, rate control, colour conversion, audio layout, progress, cancellation, and atomic output finalization.
- Compare decoded output to expected reference frames/audio and benchmark export speed.

### Gate 7 — GPU and advanced processing
- Add a GPU backend only after a documented dependency/licence decision and CPU correctness baseline.
- Compare CPU and GPU output within defined tolerances.
- Measure transfer costs, memory use, latency, and throughput on named hardware.
- Add ML/AI only as separately scoped, licensed, and testable capabilities.

### Gate 8 — Premiere-style UI integration
- Build the panel/workspace framework and visual system independently of engine internals.
- Bind each UI command to a stable public API.
- Keep unsupported controls disabled or clearly marked; do not simulate successful editing.
- Add end-to-end tests from import through timeline edit, playback, save/reopen, and export.

## 7. Decisions and blockers

### 7.1 Codec direction — owner decision recorded

The owner has authorised proceeding with **FFmpeg 9.1 dynamically linked, LGPL-only build configuration**. The selected release is FFmpeg 9.1, not the previously mentioned FFmpeg 5.5 (which is not a published FFmpeg release in the official release list). The decision and implementation gates are recorded in `docs/decisions/ADR-001-MEDIA-CODEC-PLAYBACK.md`.

This approval selects the architecture and licensing direction; it does **not** mean FFmpeg has been downloaded, built, linked, or shipped. The actual enabled components, third-party dependencies, LGPL replacement path, and patent/redistribution obligations still require verification. The built-in FFmpeg adapter will use a QCore-owned codec-provider contract rather than the current narrow third-party `.qplug` v1 importer ABI, whose frame descriptor cannot represent the full high-bit-depth/planar/HDR/audio/hardware-surface needs.

The following decisions must not be silently inferred:
- **GPU backend:** D3D11 is selected as the first Windows effect/compositor backend after a measured CPU baseline; D3D11VA is optional for hardware decode with mandatory software fallback. Implementation remains deferred until the decode/playback correctness path and CPU measurements justify it. No CUDA/OpenCL/Vulkan/DirectML backend is selected for v1.
- **Audio scope:** choose the first product requirement and target output device before implementing a broad audio subsystem.
- **Premiere project interoperability:** generated `.prproj` output remains unverified until opened and checked in the target Premiere version.
- **Studio repository:** the private repository is not in the current GitHub installation; no edits were made to it.

## 8. Audit conclusion

At the audited ref, QASSIMZ Core is a strong **desktop/platform and media-document foundation**, with tested contracts and a successful 17-job CI run. It is not yet a complete video editor engine. The highest-priority missing path is:

**FFmpeg 9.1 dynamic LGPL adapter → real decoder → playback clock/scheduler → presentation → audio synchronization → executable timeline/render graph → save/reopen → encode/mux/export.**

The correct next move is to settle the codec decision and implement one real media path end to end, while keeping the UI shell and design system separate. No claim of Premiere parity, real-time speed, or production readiness is supported until those paths are implemented and tested.

---
## Primary repository evidence

- `README.md` — current module inventory, test counts, explicit "What does not exist" section, build and CI description.
- `CMakeLists.txt` — current build membership and platform-specific targets.
- `docs/ENGINE_API.md` — public engine surfaces and threading contracts.
- `docs/QCORE_LAYERS.md` — intended L0–L5 dependency layering (requires status refresh).
- `docs/ORDER-65.md` — staged media/project/plugin/codec architecture and explicit codec owner decision.
- `docs/FEATURES.md` — historical capability inventory pinned to an earlier commit.
- `docs/QCORE_PERFORMANCE_BENCHMARK_PLAN.md` and `experiments/performance/README.md` — benchmark proposal and pending harness status.
- `docs/PROFESSIONAL-BAR.md` — colour/interchange scope and explicit lack of Premiere-open verification.
- `engine/qcore-video/include/qcore/video/backend.hpp` — decoder seam and synthetic reference backend contract.
- `engine/qcore-video/include/qcore/video/driver.hpp` and `scheduler.hpp` — request/response driver and ordered scheduling contract.
- `engine/qcore-audio/include/qcore/audio/mixer.hpp` — f32 mix bus contract.
- `engine/qcore-interchange/include/qcore/interchange/model.hpp` — sequence/track/clip/transition interchange structures.
- `engine/qcore-project/include/qcore/project/object.hpp` — typed project object/reference model.
- `engine/qcore-color/include/qcore/color/evaluator.hpp` — CPU linear-image colour evaluator.
