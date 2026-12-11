# ADR-001: Media codec and playback foundation

**Status:** Proposed. Owner decision pending. No owner decision has been recorded. See `docs/adr/ADR-001-codec-boundary.md` (added by PR #168) for the accurate status.
**Scope:** Windows x64 first; portable public engine contracts
**Applies to:** `qcore-codec`, `qcore-video`, `qcore-audio`, future `qcore-gpu`, host playback integration
**Supersedes:** Nothing. An earlier version of this line claimed to supersede the unresolved owner-decision wording in ORDER 65 Stage G; no decision has been recorded, so that claim is withdrawn. The historical order stands unchanged and implementation is not complete.

## 1. Proposed direction

If the owner approves, the direction is **FFmpeg 9.1, dynamically linked, built and distributed as an LGPL-only configuration**, behind QASSIMZ-owned codec interfaces. No owner decision has been recorded: this is a proposal awaiting the owner's decision, not an authorization. See `docs/adr/ADR-001-codec-boundary.md` (added by PR #168) for the accurate status. FFmpeg 5.5 is not a valid release target and is not selected.

The official FFmpeg download page identifies 9.1 as the stable release dated 2026-11-20. FFmpeg's licence file states that the default codebase is LGPL v2.1-or-later, while optional GPL components are enabled explicitly and change the applicable licence. The actual configured build, enabled components, linked dependencies, and shipped binaries must still be audited before release.

## 2. Architecture choice

### 2.1 Keep QASSIMZ interfaces authoritative

- `qcore-video` owns media-time scheduling, frame requests, bounded caching, cancellation, and delivery of decoded frames.
- `qcore-codec` is the L5 codec integration boundary. It owns demux/decode/encode provider contracts and format capability reporting; it does not leak FFmpeg types into public QCore headers.
- An FFmpeg adapter is a dynamically loaded implementation behind QCore-owned interfaces. No public header exposes `AVFormatContext`, `AVCodecContext`, or other FFmpeg ABI types.
- The built-in FFmpeg adapter is not forced through the current third-party `.qplug` importer ABI. That ABI's v1 frame descriptor is limited to RGBA8/RGBA16 and cannot represent the planar, high-bit-depth, HDR, audio, hardware-surface, and stream-metadata needs of a serious media pipeline. Keep the plugin ABI for its defined v1 use; design a richer codec-provider contract independently.
- `qcore-audio` remains the owner of QASSIMZ audio buffers, mixing, routing and metering. FFmpeg supplies decoded audio packets/samples through an adapter; it does not become the application audio engine.

### 2.2 First platform path

1. **Container and stream discovery:** MP4/MOV first, with explicit stream, time-base, rotation, colour, channel-layout, sample-rate and metadata reporting.
2. **Video software decode:** FFmpeg native decoder path with deterministic CPU fallback.
3. **Hardware decode:** optional D3D11VA path where the device, driver and codec profile support it. Failure to initialise or decode on hardware must fall back cleanly to software without losing seek position.
4. **Audio decode:** AAC first for the initial MP4/MOV workflow; decoded samples enter the QCore audio pipeline.
5. **Playback:** exact integer-tick clock, bounded prefetch, frame deadline scheduling, seek cancellation, presentation queue, and A/V sync. Decoding alone is not playback.
6. **Export:** separate later stage. Do not claim export support until an encoder, muxer, cancellation, finalisation and output-validation path exists.

The first end-to-end acceptance workflow is a user-owned MP4 file with H.264/AVC video and AAC audio, imported, inspected, decoded, scrubbed, played with synchronized audio, saved into a QASSIMZ project, reopened, and validated. Additional codecs and containers are declared individually as they pass fixtures and tests. This is a first vertical slice, not the final supported-format list.

## 3. FFmpeg build and distribution constraints

The build must be reproducible and pinned to the 9.1 release tag and a verified source archive hash.

Required constraints:
- Build shared libraries; do not statically link FFmpeg into QASSIMZ release binaries.
- Configure with `--disable-gpl` and `--disable-nonfree`.
- Do not enable GPL/nonfree libraries or filters through indirect dependencies.
- Audit every enabled external library and codec component; the global configure flags alone are not a substitute for a component-level licence inventory.
- Ship the corresponding licence notices and the exact FFmpeg source/build recipe, including modifications (if any), in the release compliance materials.
- Preserve LGPL-required user ability to replace/modify the dynamically linked FFmpeg libraries; verify the Windows DLL loading and replacement path in a clean installed build.
- Do not bundle third-party codec libraries until their licences, redistribution rights and any applicable patent obligations have been reviewed.
- Do not claim that LGPL approval resolves codec patent, trademark, export-control, or jurisdiction-specific obligations. Those are separate release checks.

No FFmpeg binaries are copied into the repository by this ADR. Dependency acquisition, build integration and packaging happen in separate reviewed changes.

## 4. Windows and GPU strategy

Windows x64 is the first product target because the current host and CI are Windows-oriented. Use D3D11 as the first QASSIMZ GPU/effect backend when the GPU stage is authorised by measured CPU limits. Use D3D11VA as an optional decoder acceleration path where supported, but keep decode and effect/compositor acceleration as separate capabilities.

Do not add CUDA, OpenCL, Vulkan, DirectML, or a multi-GPU abstraction in the first implementation. Do not make hardware acceleration a requirement for correct playback. Establish a CPU correctness baseline first, then compare D3D11 output and performance against it.

The architecture should not preclude macOS or Linux, but cross-platform GPU backends are not part of the first milestone.

## 5. Quality gates

No milestone is complete based on a successful compile alone.

### Gate A — Dependency and licence
- Pinned FFmpeg 9.1 source and reproducible build.
- Machine-readable enabled-component inventory and human-readable licence note.
- CI checks that reject GPL/nonfree configuration and unexpected linked libraries.
- Installed-app test proving dynamic DLL loading and replacement/relink behaviour.

### Gate B — Decode correctness
- Fixtures with provenance, hashes, expected stream metadata, timestamps and frame checks.
- H.264 8-bit 4:2:0 + AAC initial vertical slice.
- Exact rational time-base handling; no float seconds as the source of truth.
- Seek, non-zero start timestamps, variable frame rate, truncated/corrupt files, cancellation, end-of-stream and decoder reset tests.
- Pixel-format and colour metadata are preserved; conversion to display pixels occurs at a named pipeline boundary.

### Gate C — Playback correctness
- Play/pause/stop/seek state machine.
- Bounded queues and explicit back-pressure.
- No stale frame presentation after a seek.
- A/V sync tests over short and long clips, underrun handling, dropped-frame accounting and deterministic shutdown.
- Software fallback when D3D11VA is unavailable or fails.

### Gate D — Performance
- Record machine CPU, GPU, driver, RAM, media properties, resolution, frame rate and codec profile.
- Measure decode throughput, timeline playback FPS, dropped frames, seek latency, audio underruns, CPU/RAM/VRAM and export throughput when export exists.
- Publish results only with repeatable fixtures and correctness checks. Do not claim Premiere parity from a single benchmark.

### Gate E — Product workflow
- Import → metadata → source playback → timeline playback → save → close → reopen → relink/missing-media handling.
- A test project must survive application restart with exact timeline positions and media references.
- Export is a separate gate and must validate the produced media with an independent probe/decode pass.

## 6. Why this is the selected route

Adobe documents Mercury Playback Engine as a GPU-assisted system in which CPU and GPU share work, with GPU acceleration for selected effects, image processing, colour conversion and scaling; it also documents hardware decoding for selected H.264/HEVC profiles and hardware/driver combinations. That supports a hybrid CPU/GPU architecture with explicit hardware-decode capability detection and software fallback—not a GPU-only design.

FFmpeg is selected as the first broad media foundation because it provides separate libraries for codec decode, container/stream I/O, filtering, device access, resampling and scaling, and has a documented LGPL build path. It is not represented as Adobe's internal codec stack or as proof of identical format coverage or performance.

## 7. Non-goals and clean-room boundary

- Do not copy Adobe code, headers, proprietary SDK material, bundled binaries, LUTs, models, presets or shaders.
- Do not reverse engineer protected internals or rely on modified Adobe binaries.
- Do not claim exact Adobe output or implementation parity. Compare documented user-visible behaviour and supported workflows using independently created fixtures and explicit tolerances.
- Do not claim "Premiere-compatible" project output until it is tested in an authorised target Premiere version; report interoperability as a separately verified result.

## 8. References

- FFmpeg official release list: https://www.ffmpeg.org/download.html
- FFmpeg licence: https://github.com/FFmpeg/FFmpeg/blob/master/LICENSE.md
- FFmpeg Windows build/platform notes: https://www.ffmpeg.org/platform.html
- Adobe Mercury Playback Engine overview: https://helpx.adobe.com/premiere/desktop/get-started/download-and-install/mercury-playback-engine-gpu-accelerated-in-premiere.html
- Adobe supported hardware-decoding codecs: https://helpx.adobe.com/premiere/desktop/get-started/technical-requirements/supported-codecs-and-drivers-for-hardware-accelerated-decoding.html

---
**Implementation state:** Decision pending; no decoder or playback implementation is claimed by this document.
