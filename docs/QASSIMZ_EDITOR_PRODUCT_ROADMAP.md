# QASSIMZ Editor — Product and Engine Execution Roadmap

**Status:** Proposed execution baseline; owner has delegated technical choices on 2026-12-10.
**Target:** Windows x64 first, native C++20 engine, QASSIMZ-owned UI and APIs.
**Reference product:** Publicly observable Adobe Premiere Pro workflows and documented behaviour.
**Rule:** This is a clean-room product roadmap, not a claim of Adobe source, internal implementation, or output parity.

## 1. Product objective

Build a professional non-linear video editor whose core workflows can be compared against Premiere using repeatable, independently authored test projects and media. The goal is comparable user-facing capability and reliability—not copying Adobe internals or proprietary assets.

The UI and engine are separate products with a stable contract:
- The engine owns project state, media, timing, decode, edit evaluation, effects, audio, colour, render and export.
- The UI owns panels, workspaces, controls, keyboard interaction, accessibility and presentation.
- UI controls may invoke only implemented engine commands. Unsupported features remain clearly disabled or labelled experimental.

## 2. Product capability map

| Product area | Required QASSIMZ capability | Engine owner / dependency |
|---|---|---|
| Project lifecycle | New/open/save/save-as, autosave, recovery, version migration, missing-media relink | `qcore-project`, `qcore-storage`, `qcore-doc` |
| Media ingest | File/folder import, stream metadata, thumbnails, waveforms, stills, audio, video, image sequences | `qcore-codec`, `qcore-image`, `qcore-media` |
| Project/bin management | Bins, search, sort, labels, metadata, duplicate handling, offline/online state | `qcore-project`, metadata service |
| Source monitor | Source playback, in/out, frame step, jog/shuttle, fit/zoom, overlays | `qcore-video`, playback service, host presentation |
| Timeline editing | Sequences, tracks, clip insert/overwrite/replace, trims, ripple/roll/slip/slide, snapping, track targeting, sync lock, markers | `qcore-project`, `qcore-doc`, timeline evaluator |
| Program monitor | Composited sequence output, safe areas, guides, overlays, playback quality | compositor/render graph, host presentation |
| Playback | Clock, scheduling, cache, buffering, seek, dropped-frame accounting, audio sync | `qcore-video`, `qcore-audio` |
| Audio | Decode, routing, gain, pan, mute/solo, automation, waveform, meters, effects, device output | `qcore-audio`, `qcore-codec` |
| Effects and transitions | Effect registry, parameter definitions, keyframes, ordering, transitions, masks, transforms, blend modes | `qcore-plugin`, effect graph, compositor |
| Colour | Input/output transforms, working spaces, scopes, primary/secondary grading, LUT import, HDR metadata and output transforms | `qcore-color`, OCIO adapter, GPU backend |
| Titles and graphics | Text layers, shape/vector primitives, typography, templates, motion properties | `qcore-text`, graphics renderer |
| Captions/transcription | Caption tracks, timing/editing/import/export; transcription as a separately licensed optional service | text/media services |
| Proxies and optimized media | Proxy creation/attach/detach, relink, resolution switching, cache invalidation | codec, storage, project |
| Multicam and sync | Multicam source groups, angle switching, audio waveform/timecode sync | timeline evaluator, audio/video |
| Export/delivery | Presets, format/codec options, render queue, progress, cancel/resume policy, muxing, validation | `qcore-codec`, render graph |
| Extensibility | Versioned effect/importer/exporter/audio plugin contracts, safe discovery, diagnostics | `qcore-plugin`, isolated hosts later |
| Automation | Stable documented command API and scripting only after project/command contracts stabilize | command service, host bridge |
| Collaboration | Shared project/session model only after single-user save/recovery and conflict semantics are stable | project/storage/IPC |
| Workspace/UI | Docking, tabs, panel layouts, menus, shortcuts, context menus, preferences, HiDPI | host/UI layer; not media engine |

This list is the product scope. It is not a statement that these features already exist.

## 3. Architecture decisions

1. Keep the existing L0–L5 dependency direction. Do not let the host/UI become a dependency of engine modules.
2. Keep integer media ticks and rational frame rates as the only timeline truth. Do not store timeline time as floating-point seconds.
3. Make one canonical editable project model. Interchange readers/writers adapt to it; they are not competing sources of truth.
4. Use FFmpeg 9.1 dynamically linked in an LGPL-only build for the first broad codec/container provider, as recorded in ADR-001.
5. Use QCore-owned codec interfaces. Do not expose FFmpeg structs in public headers and do not force the built-in codec through the limited third-party importer ABI.
6. Windows x64 is first. D3D11VA is optional hardware decode with software fallback; D3D11 is the first future effect/compositor GPU backend after CPU correctness and profiling.
7. Keep audio engine, decoder, timeline evaluator, compositor and exporter as separable services with explicit ownership and bounded queues.
8. All long-running media work is cancellable and must have bounded memory, explicit error states, and diagnostics.
9. Every project edit is a command with undo/redo semantics. Autosave/recovery must not mutate project state invisibly.
10. Do not ship Adobe binaries, code, SDK material, presets, LUTs, models, or shaders. Use independently created assets and documented public behaviour.

## 4. Implementation gates — dependency order

### Gate 0 — Architecture and contract freeze
- Reconcile current module maps and stale feature inventories.
- Name the canonical project/document model and map interchange to it.
- Define stable public APIs for import, media references, edit commands, playback, render and export.
- Define error codes, cancellation, thread ownership, diagnostics and resource budgets.
- Add a capability registry so the UI can ask whether a feature is supported.

**Exit:** architecture decision records accepted; API contracts and ownership diagrams reviewed; no duplicate source of truth.

### Gate 1 — First real media vertical slice
- Pin and build FFmpeg 9.1 dynamically with LGPL-only configuration.
- Implement MP4/MOV stream probing and H.264 8-bit 4:2:0 + AAC decode.
- Preserve rational timestamps, non-zero start times, rotation and colour metadata.
- Add software decode first; add D3D11VA only behind the same provider contract with safe fallback.
- Import, show metadata, create thumbnails and play a source clip.

**Exit:** real user-owned fixtures pass metadata/decode/seek/corrupt-input tests; DLL licence and replacement checks pass.

### Gate 2 — Playback engine
- Monotonic media clock and explicit playback state machine.
- Deadline-driven decode requests and bounded prefetch.
- Frame presentation queue, pause/seek cancellation, end-of-stream and dropped-frame accounting.
- Audio device output and clock-master policy; long-duration A/V sync tests.
- Separate source and sequence playback contexts.

**Exit:** continuous source playback and scrubbing work; seek never presents stale frames; audio sync stays within a measured tolerance on test fixtures.

### Gate 3 — Canonical project and executable timeline
- Canonical project graph with media items, bins, sequences, tracks, clips, transitions and stable object identity.
- Edit commands: insert, overwrite, replace, lift, extract, trim, ripple, roll, slip, slide, move, split, link/unlink, group, markers.
- Exact source-to-sequence time mapping, speed changes and variable frame-rate policy.
- Undo/redo for every edit command and crash-safe save/reopen.
- Interchange adapters map to/from the canonical model and report unsupported fields.

**Exit:** edit-session fixture can be reopened with identical clip positions, links, keyframes and media references; all commands undo/redo exactly.

### Gate 4 — Render graph and compositing
- Deterministic frame evaluation at an integer sequence tick.
- Track order, transforms, opacity, blend modes, transitions, masks and effect ordering.
- CPU reference renderer first; golden-frame tests authored independently.
- Cache keys include project revision, source identity, effect parameters and colour state.
- GPU backend only after profiling shows CPU ceiling and CPU output is the correctness oracle.

**Exit:** deterministic known-frame renders and timeline playback for multi-track sequences; CPU/GPU output tolerance documented.

### Gate 5 — Full audio workflow
- Multiple audio tracks, routing, gain/pan, mute/solo, automation and meters.
- Waveform generation, resampling, channel mapping and audio effects.
- WASAPI shared-mode default, with exclusive mode considered only after device compatibility tests.
- Audio scrubbing, sync locks, fades/crossfades and audio export.

**Exit:** multi-track audio edit, playback, save/reopen and render/export fixtures pass; underruns and latency are measured.

### Gate 6 — Effects, colour, text and graphics
- Versioned effect registry and parameter UI schema.
- Keyframe interpolation and animation curves.
- Transform, crop, opacity, blur/sharpen, chroma/luma key, masks and transitions as independently implemented effects.
- Colour management with declared working/output spaces, input transforms, LUT loading from user paths, scopes and HDR metadata.
- Text shaping/layout, vector shapes, titles and motion controls.
- Third-party plugins only after ABI, crash isolation and licensing review.

**Exit:** each effect has parameter, boundary, keyframe, render and undo tests; colour test charts and scopes are reproducible.

### Gate 7 — Proxies, multicam, captions and media management
- Proxy create/attach/relink and deterministic online/offline state.
- Multicam sync/angle selection and sequence nesting.
- Caption import/edit/export; transcription remains optional and separately scoped.
- Media metadata, search, bins, labels and relink workflows.

**Exit:** proxy round trips, multicam edit and caption export fixtures survive save/reopen.

### Gate 8 — Export and delivery
- Export profiles, codec/container options, audio/video mux, progress, cancellation and atomic finalization.
- Render queue and background worker process.
- Validate exported files by independently probing and decoding them.
- Hardware encode is optional and capability-detected; software path remains available.
- No export preset is called supported until a full fixture passes.

**Exit:** repeatable export with frame/audio validation, crash-safe output and performance report.

### Gate 9 — Premiere-referenced UI and workflow coverage
- Reconstruct panel system, docking, workspaces, menus, shortcuts, monitor controls, project/bin, timeline, effects, audio, colour, text/captions and export surfaces.
- Use screenshots and interaction traces from a lawful, installed reference version for visual/behavioural comparison.
- Each panel action maps to a named engine command or service.
- Accessibility, keyboard navigation, HiDPI, multi-monitor and workspace persistence.
- Automated UI workflows run against deterministic sample projects.

**Exit:** feature matrix records implemented/partial/not implemented per workflow; no decorative controls masquerade as working features.

### Gate 10 — Performance and release readiness
- Standard benchmark suite across 1080p, 4K and higher-resolution media where hardware permits.
- Measure decode FPS, playback FPS, dropped frames, seek latency, render/export throughput, audio underruns, CPU, RAM, GPU, VRAM and disk I/O.
- Test cold/warm cache, long timelines, many tracks/effects, variable frame rate and mixed media.
- Crash recovery, installer/update, dependency inventory, signing, security and licence review.
- Publish machine-specific results; never infer parity from one machine.

**Exit:** all release blockers closed, reproducible benchmarks published, compatibility matrix and known limitations visible to users.

## 5. Reference comparison method

For every target workflow:
1. Define a user-visible task in neutral language.
2. Capture the reference version/build, OS, project settings, source-media properties and exact steps.
3. Create an independent fixture and expected result. Never use Adobe binaries or assets as QASSIMZ test inputs unless the asset is user-owned and legally usable.
4. Record QASSIMZ result, limitations, visual differences, timing and errors.
5. Classify each item: implemented, partial, unsupported, or not yet tested.
6. Repeat after changes and keep the evidence with the test.

Comparison dimensions:
- Functional correctness and editing semantics.
- Timeline/timecode accuracy.
- Image/audio quality and colour management.
- Playback stability and responsiveness.
- Export correctness and throughput.
- UI layout, panel interactions, shortcuts and accessibility.
- Project persistence, recovery and interchange.

Do not collapse these into a single "same as Adobe" score.

## 6. Immediate execution queue

1. Merge/review the current engine audit and accepted ADR-001.
2. Add a reproducible FFmpeg 9.1 LGPL-only dependency build, pinned source hash and licence/component inventory.
3. Implement the QCore codec-provider contract without leaking FFmpeg types.
4. Implement MP4/MOV probe + H.264/AAC decode fixtures.
5. Connect decoded frames to the existing qcore-video scheduler and cache.
6. Add source monitor playback with clock, seek, cancellation and presentation.
7. Add WASAPI output and A/V sync.
8. Only then start timeline execution and render graph integration.

## 7. Release truth

A feature is "implemented" only when it has:
- A public contract and a real implementation.
- Unit and integration tests.
- Error, cancellation and resource-limit handling.
- A user workflow that exercises it.
- Save/reopen coverage where project state is involved.
- A benchmark where performance is part of the claim.
- Documented licence/provenance for external components.

A module compiling, a mock frame, a static UI panel, or a green CI run is not sufficient on its own.
