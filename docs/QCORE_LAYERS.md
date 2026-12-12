# QCore layer map

> Record, not a decision. This is the layer map for ORDER 65 Stage A.
> It restates section 2 of `docs/ORDER-65.md` exactly: the six-layer
> table from section 2.1 with its evidence column kept, and the
> dependency rule from section 2.2 as numbered rules. Existing
> modules are inventoried from `engine/` as it stood when this map
> was written, and every existing engine module appears exactly once.
> Section 4 records which of the planned modules have since landed.
> No commit is pinned here on purpose: a pinned inventory goes stale
> silently, so read `engine/` for the current list.

## 1. The six layers (ORDER-65 section 2.1)

| Layer | qcore modules | Owns | Adobe analogue, and the evidence |
| --- | --- | --- | --- |
| **L0 process shell** | `apps/qassimz-host` (`qassimz-host.exe`), `qassimz-ipc-worker.exe`, a headless entry when one is needed | Entry point, window and WebView2 creation, process lifetime, nothing reusable and nothing testable outside a running process | `Adobe Premiere Pro.exe` 7.6 MB importing 14 libraries, plus `PProHeadless.exe` 214 KB `[D01 §4]`. The thin exe is the fact; the boot sequence is that the exe loads the framework and the framework loads everything else `[D02 §4]` |
| **L1 foundation** | `qcore-base` (types, `result`/error model, module registry), `qcore-logging`, `qcore-json`, `qcore-diagnostics` | Everything with no dependency beyond the standard library and the OS: values, errors, identity of modules, log, crash, JSON | `dvacore` imported by 576 binaries, `ASLFoundation` 154, `U` 145 `[D02 §2]`. One registry every module registers with, rather than a link graph `[D02 §4]` |
| **L2 platform services** | `qcore-ipc`, `qcore-storage`, `qcore-security` | Crossing a process boundary, surviving a reboot, proving who is on the other end | `dynamiclinkmanager.exe` + `PProDynamicLinkServer.dll` as a separate process `[D02 §7]`; `TeamProjectsLocalHub.exe` as a local server `[D02 §7]`; `dvaappsupport` 144 for preferences and paths `[D02 §2]` |
| **L3 media and document core** | `qcore-media` (new), `qcore-image`, `qcore-color`, `qcore-doc`, `qcore-project` (new), `qcore-interchange`, `qcore-fonts` (new) | Pixels, ticks, typed properties, sequences, and the file formats that are documents rather than media | `dvamediatypes` 199 and `VideoFrame` 191 `[D02 §2]`; `Backend.dll` as the project and editing engine, 33.3 MB and 3,515 exports `[D02 §3]`; the `.prproj` property model `[D05 §1]` |
| **L4 hosts** | `qcore-host` (UI bridge, worker supervision), `qcore-plugin` (new: registry, ABI, lifecycle) | Turning a foreign artifact into a participant: a web page behind a message bridge, a third-party DLL behind a versioned ABI | `ImporterHost` 650 exports, `ExporterHost` 45, `VideoFilterHost`, `AudioFilterHost`, `TransmitHost`, `PlayerHost`, `dvaaudiopluginhost` `[D03 §7]`; `prm.dll` discovery and metadata-before-load `[D03 §2][D03 §7]`; `dvauxphost` and `csxsmanager` for the web surfaces `[D02 §4]` |
| **L5 backends** | `qcore-codec` (new), `qcore-gpu` (new), `qcore-ml` (deferred) | The platform-specific heavy lifting behind one narrow interface each: decode and encode, GPU submission, model inference | The codec stack as separate vendor libraries behind `CodecSupport`/`MCSupport` `[D06 §1]`; `GPUFoundation` 162 with five backends behind `GPUSniffer` `[D06 §2]`; `onnxruntime` + `DirectML` + `MLFoundation` `[D06 §3]` |

## 2. Dependency rule (ORDER-65 section 2.2)

1. A module may include headers from its own layer or any lower layer.
2. A module may not include a header from a higher layer.
3. A public header may not name a higher-layer type, even in a forward declaration.
4. L5 modules are loaded by L4 and L3 through an interface L3 owns; nothing in L3 links an L5 library, so a build without a codec backend still links and a test of L3 runs with no backend present.
5. L0 may include anything, because it is the composition root, and nothing may include L0.
6. The rule is enforced by review and by the layer map in `QCORE_LAYERS.md`; a module that needs a higher layer's type is in the wrong layer, and the fix is to move the type down or the module up, never to add an include.

Because nothing may include L0, an L1 module may in practice include L1 headers only, beyond the standard library and the OS.

## 3. Existing modules, one row each

Every module under `engine/` at the inventory point appears exactly once in this table. L0 is not an engine module: today it is the `apps/qassimz-host` executables (`qassimz-host.exe`, `qassimz-ipc-worker.exe`) named in the layer table above.

| Module | Layer | What it may include |
|---|---|---|
| `qcore-base` | L1 foundation | `qcore-base` is in L1 and may include L1 headers only. |
| `qcore-logging` | L1 foundation | `qcore-logging` is in L1 and may include L1 headers only. |
| `qcore-json` | L1 foundation | `qcore-json` is in L1 and may include L1 headers only. |
| `qcore-diagnostics` | L1 foundation | `qcore-diagnostics` is in L1 and may include L1 headers only. |
| `qcore-ipc` | L2 platform services | `qcore-ipc` is in L2 and may include L2 and L1 headers. |
| `qcore-storage` | L2 platform services | `qcore-storage` is in L2 and may include L2 and L1 headers. |
| `qcore-security` | L2 platform services | `qcore-security` is in L2 and may include L2 and L1 headers. |
| `qcore-image` | L3 media and document core | `qcore-image` is in L3 and may include L3, L2 and L1 headers; it may not link an L5 library. |
| `qcore-color` | L3 media and document core | `qcore-color` is in L3 and may include L3, L2 and L1 headers; it may not link an L5 library. |
| `qcore-text` | L3 media and document core | `qcore-text` is in L3 and may include L3, L2 and L1 headers; it may not link an L5 library. |
| `qcore-fonts` | L3 media and document core | `qcore-fonts` is in L3 and may include L3, L2 and L1 headers; it may not link an L5 library. |
| `qcore-doc` | L3 media and document core | `qcore-doc` is in L3 and may include L3, L2 and L1 headers; it may not link an L5 library. |
| `qcore-interchange` | L3 media and document core | `qcore-interchange` is in L3 and may include L3, L2 and L1 headers; it may not link an L5 library. |
| `qcore-host` | L4 hosts | `qcore-host` is in L4 and may include L4, L3, L2 and L1 headers. |
| `qcore-media` | L3 media and document core | `qcore-media` is in L3 and may include L3, L2 and L1 headers; it may not link an L5 library. |
| `qcore-audio` | L3 media and document core | `qcore-audio` is in L3 and may include L3, L2 and L1 headers; it may not link an L5 library. |
| `qcore-video` | L3 media and document core | `qcore-video` is in L3 and may include L3, L2 and L1 headers; it may not link an L5 library. |
| `qcore-project` | L3 media and document core | `qcore-project` is in L3 and may include L3, L2 and L1 headers; it may not link an L5 library. |
| `qcore-render` | L3 media and document core | `qcore-render` is in L3 and may include L3, L2 and L1 headers; it may not link an L5 library. |
| `qcore-metadata` | L3 media and document core | `qcore-metadata` is in L3 and may include L3, L2 and L1 headers; it may not link an L5 library. |
| `qcore-vector` | L3 media and document core | `qcore-vector` is in L3 and may include L3, L2 and L1 headers; it may not link an L5 library. |
| `qcore-plugin` | L4 hosts | `qcore-plugin` is in L4 and may include L4, L3, L2 and L1 headers. |
| `qcore-livelink` | L4 hosts | `qcore-livelink` is in L4 and may include L4, L3, L2 and L1 headers. |
| `qcore-gpu` | L5 backends | `qcore-gpu` is in L5 and may include L4, L3, L2 and L1 headers. |

## 4. Modules that were new in this map

These modules are named as new in the section 2.1 table. Twelve of the fifteen now exist on `main`; the rest are still planned (qcore-codec links FFmpeg under the licence decision recorded on 2026-12-12 and its decode surface is the next item; qcore-gpu and qcore-ml are deferred). The status column is a fact about `engine/` on the date below, not a promise, so check `engine/` for the current list.

| Module | Planned layer | Status |
|---|---|---|
| `qcore-media` | L3 media and document core | exists on `main`, merged in PR #108 (`5581aac`, 2026-12-09) |
| `qcore-project` | L3 media and document core | exists on `main`, landed in PR #111 (`7d9af34`, 2026-12-09) |
| `qcore-plugin` | L4 hosts | exists on `main`, merged in PR #116 (`0ecf833`, 2026-12-09) |
| `qcore-fonts` | L3 media and document core | exists on `main` (ORDER 66 Stage B, REG-188); index, `file_source` and the store. It links `qcore-base`, `qcore-json`, `qcore-logging`, `qcore-storage` and `qcore-security` |
| `qcore-audio` | L3 media and document core | exists on `main` (audio Stage A, REG-190, merged); sample formats, channel layouts, buffer and block descriptors, the f32 mix bus and the metering path. It links `qcore-base` only, and carries no codec, no file I/O and no device yet |
| `qcore-video` | L3 media and document core | on `main` (video Stage A REG-192, Stage B REG-193, Stage C REG-195); the owning frame over `qcore-media`'s descriptor, the frame request/response pair, a bounded frame cache with one documented eviction rule, the decode scheduler skeleton, the decoder backend seam with its explicit running/ended/failed terminal state, one portable reference backend and the driver that joins them. It links `qcore-base` and `qcore-media`, and carries no container, no real decoder, no GPU surface and no audio sync yet |
| `qcore-text` | L3 media and document core | ORDER 68 Stage A (REG-194); styles, glyphs, shaped runs and lines as value types, with the empty-input shaping contract. It depends on `qcore-base` and `qcore-image` headers only, and carries no shaping engine, no opened font and no pixels yet; FreeType and HarfBuzz arrive statically linked in Stage B |
| `qcore-codec` | L5 backends | planned; links FFmpeg under the 2026-12-12 licence decision (LGPL-only, dynamic), decode surface next |
| `qcore-gpu` | L5 backends | exists on `main` (Stage A, REG-202, merged in PR #162); portable device contract with texture descriptors, a 16384 dimension cap and a 256 MiB per-surface cap, error block 15001-15099. It links `qcore-base` only, and binds no D3D11 or D3D12 backend yet |
| `qcore-ml` | L5 backends | planned (deferred) |
| `qcore-render` | L3 media and document core | exists on `main` (Stage A, REG-205, merged in PR #160); render graph DAG compiler and bounded LRU tile cache, error block 16001-16099. It links `qcore-base` only, and binds no GPU backend yet |
| `qcore-metadata` | L3 media and document core | exists on `main` (Stage A, REG-208, merged in PR #165); XMP-class packet with rating, color label, deduplicated keywords and JSON round-trip, error block 17001-17099. It links `qcore-base` and `qcore-json`, and carries no XMP/XML serialisation or file embedding yet |
| `qcore-vector` | L3 media and document core | exists on `main` (Stage A, REG-209, merged in PR #170); 2D Bezier path model with bounds and deterministic SVG serialisation, error block 18001-18099. It links `qcore-base` only, and binds no rasteriser yet |
| `qcore-livelink` | L4 hosts | exists on `main` (Stage A, REG-210, merged in PR #173); Live Link session registry with monotonic revision guard and bounded frame handoff descriptors, error block 19001-19099. It links `qcore-base` only, and binds no shared-memory transport yet |

## 5. Notes from section 2

Why L3 is one layer (section 2.3): the media types, the project model, the colour pipeline and the still codecs are one layer because a frame and a sequence are read together by everything above them; splitting them would put the frame type in two places, and the dossier's frame type is the most-imported type in the product.

What L0 must not do (section 2.4): L0 never owns a type, a register, a file format or a policy; if a second executable would need it, it belongs in L1 or above.

## 6. Known gap in this map

`engine/qcore-app` (the suite application registry, manifest validator and per-app path resolution) exists on `main` but has no row in section 3, although this map says every module under `engine/` appears exactly once. Its CMake links `qcore-base` and `qcore-json` only, so today it includes L1 headers only and fits any layer. Which layer it belongs in is an owner decision that this file does not make; once taken, add its row to section 3.
