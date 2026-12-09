# Feature inventory: what the Premiere Pro 2025 dossier evidences, and where qcore stands

Reference inventory, not a plan. The plan is ORDER 65. This file answers one question per row: does the dossier show the capability exists in Premiere, and does qcore have it today?

Sources: the owner's static survey of Adobe Premiere Pro 2025 (25.1.0.73), nine documents plus a computed layer graph, delivered 2026-12-09. Citations are `[Dxx §n]` as in ORDER 65. qcore status is read from `main` at `1dac5e4a` (PR #106 merge): the module list, `docs/ENGINE_API.md`, the public headers of `qcore-interchange` and `qcore-doc`, and the suite names in `.github/scripts/expected_counts.json`.

**Status values.** `exists` means a shipped qcore module does it today and a test suite covers it. `partial` means something in the tree does part of it, named in the row. `missing` means nothing in the tree does it. `deferred` means ORDER 65 explicitly places it after v1, with the trigger. `n/a` means the dossier does not evidence the capability at all.

**Inference** is marked inline. Every other row is a fact from the cited section.

## 1. Editing and timeline

| Capability | Evidence | qcore status | Reason / note |
| --- | --- | --- | --- |
| Multi-track sequence with video and audio tracks | `[D05 §1]` (`VideoClipTrack`, track objects); `[D04 §3]` (`videoTracks`, `audioTracks`, `addTracks`) | partial | `qcore-interchange` carries `sequence`/`track`/`clip_item` with integer ticks; there is no editor and no UI |
| Clip in/out points, start/end on a track | `[D05 §1]`; `[D04 §3]` (`createSubClip`, `convertImageSequencesToClips`) | partial | Model only, as above |
| Transitions between clips | `[D04 §3]` (`addTransition`); `[D05 §1]` | partial | `transition_ref` exists in the interchange model; no evaluator |
| Keyframed effect parameters | `[D05 §1]` (`IsTimeVarying`, `StartKeyframe*`) | missing | ORDER 65 Stage C |
| Undo/redo history | dossier silent | exists | `qcore-doc` `undo_stack` + `command`, with merge, macros and clean state |
| Markers | `[D04 §3]` (`createMarker`, `deleteMarker`) | partial | `marker` in the interchange model |
| Nested sequences | `[D05 §1]` (node objects); `[D03 §5]` (FCPX converter) | missing | Not modelled |
| Proxies attach/detach | `[D04 §3]` (`attachProxy`, `detachProxy`, `changeMediaPath`) | missing |: |
| Multicam editing | no multicam object named anywhere in the dossier | n/a | Dossier is silent |
| Captions and transcripts as timeline objects | `[D04 §3]` (`createCaptionTrack`, `containsSpeechTrack`); `[D06 §3]` | missing | Depends on the audio pipeline and the speech models, both deferred |
| Automatic reframe / scene detection as edit operations | `[D04 §3]` (`autoReframeSequence`); `[D06 §5]` | deferred | Needs `qcore-ml`, deferred in ORDER 65 §6 |
| Workspace layouts, panel sizes | `[D05 §8]` (`*WORKSPACELAYOUT.xml`, `prop.pair`/`prop.list`) | missing | UI layer not started |

## 2. Effects, transitions and the plugin surface

| Capability | Evidence | qcore status | Reason / note |
| --- | --- | --- | --- |
| Native video filters (`FilterMain`, 120 plugins) | `[D03 §2]` | deferred | The plugin ABI hosts a video-effect class in v1 (ORDER 65 §3.2); the catalogue of built-ins is not in v1 |
| After Effects effect ABI (`EffectMain` 149, `EffectMainExtra` 151, `EffectMainExtra2` 15) | `[D03 §2]` | deferred | qcore's ABI is its own; AE binary compatibility is not a goal (ORDER 65 §7) |
| GPU filter entry point (`xGPUFilterEntry`, 52 plugins) | `[D03 §2]`; `[D06 §2]` | deferred | Waits on `qcore-gpu` (ORDER 65 §5.4) |
| Audio filters (DVA filter set, one VST3) | `[D01 §2]` (`dvaaudiofilters`, 84 files); `[D03 §9]` (`Radar.vst3`) | deferred | No audio pipeline exists at all (ORDER 65 §3.5) |
| Transmit / fullscreen / SRT output (`xTransmitEntry`, 6) | `[D03 §2]` | deferred | No playback surface |
| Project converters (AAF, ALE, FCPX, IMF, OTIO) | `[D03 §5]` | partial | Native readers/writers in `qcore-interchange`: XMEML v4/v5, OTIO, FCPXML 1.9-1.11 read, EDL CMX 3600, `.fcproj`, `.prproj`. AAF and IMF are missing |
| Effect parameter metadata (control type, bounds, units, name) | `[D05 §1]` (`Param` fields); `[D05 §2]` (`.epr` `ExporterParam`) | missing | ORDER 65 Stage C defines the types |
| Built-in "fake" effects defined by data (`PresetEffects.xml`, 109 `<Effect>`) | `[D03 §6]` | missing | No equivalent catalogue |
| Colour controls as a built-in effect (11 controls, 12 presets) | read from `main`, not from the dossier | exists | `qcore-color` `effect_defs()`, 11 controls, 12 catalogue presets |
| Plugin discovery by metadata before load | `[D03 §2]` (`PluginDataEntryFunction` 393, no `PiPL` anywhere) | missing | ORDER 65 Stage F |
| Plugin isolation / sandbox | `[D07 §3]` item 4: plugins run in-process with none | deferred | In-process in v1, with the mitigations in ORDER 65 §3.6 |

## 3. Import

Adobe ships 39 importers `[D03 §3]`. Grouped by what qcore does with them today.

| Capability | Evidence | qcore status | Reason / note |
| --- | --- | --- | --- |
| Still images: PNG, JPEG, TIFF | `[D03 §3]` (`ImporterPNG`, `ImporterJPEG`, `ImporterTiff`) | exists | `qcore-image` decode layer, ORDER 55, REG-160; suites `ImagePng`, `ImageJpeg`, `ImageTiff` |
| Still images: BMP, GIF first frame, multi-still | `[D03 §3]` (`ImporterGraphics`, `ImporterMultiStill`) | partial | No suite named for BMP or GIF exists in this read of the tree; the decoders may live inside `ImageDecode`/`ImagePixel`. Unverified, not confirmed |
| Layered documents: PSD | `[D03 §3]` (`ImporterPhotoshopProxy`) | exists | `qcore-image` PSD reader with layer flattening |
| Vector: SVG | `[D03 §3]` (`ImporterSVG`) | exists | `qcore-image` (suite `ImageSvg`) |
| Illustrator: AI, EPS | `[D03 §3]` (`ImporterAIEPS`) | missing | No reader |
| WebP, Krita, XCF, OpenRaster, Paint.NET, PDF | not in the dossier's 39 importer names | exists | `qcore-image` reads them (suites `ImageWebp`, `ImageKraXcf`, `ImageOraPdn`, `ImagePdf`). Inference: Premiere reaches WebP through `ImporterFFMPEG` rather than a named importer |
| Video containers: AVI, MP4, MPEG, MXF, QuickTime, Windows Media, XDCAM-EX | `[D03 §3]` | deferred | No video decode path; `qcore-codec` (ORDER 65 Stage G) is the boundary |
| Camera raw and high-bit-depth stills: DPX, OpenEXR, ARRIRAW, RED, F65, Sony RAW | `[D03 §3]`; `[D06 §1]` | deferred | Same boundary; each is a vendor SDK or a codec decision |
| Audio: AIFF, MP3, Wave | `[D03 §3]` | deferred | No audio pipeline |
| Synthetic media: bars and tone, colour matte, black, leader, transparent matte | `[D03 §3]` | missing | Cheap to add; not in any order yet |
| Captions and transcripts as importable media | `[D03 §3]` (`ImporterCaptioning`, `ImporterSyntheticCaption`, `ImporterSyntheticTranscript`) | missing | Depends on `qcore-ml` |

## 4. Export

Adobe ships 23 exporters `[D03 §4]`.

| Capability | Evidence | qcore status | Reason / note |
| --- | --- | --- | --- |
| Still encode: PNG 8/16-bit, TIFF 16-bit, PSD 16-bit and 32-bit float, JPEG 8-bit | `[D03 §4]` (`ExporterPNG`, `ExporterTIFF`, `ExporterJPEG`) | exists | `qcore-color` still encoders (ORDER 64 §1) |
| Still encode: BMP, Targa, GIF, DPX, OpenEXR | `[D03 §4]` | missing | Not ordered yet |
| Video encode: MPEG-2, MPEG-4, MXF, QuickTime, Windows Media, P2, XDCAM-HD, AVC-Intra | `[D03 §4]`; `[D06 §1]` | deferred | Needs an encoder behind `qcore-codec` (ORDER 65 §3.5) |
| Audio encode: AIFF, MP3, Wave | `[D03 §4]` | deferred | No audio pipeline |
| Project interchange export: XMEML, OTIO, EDL, `.prproj`, `.qdproj` | `[D03 §5]` for the converter list; qcore's own writers read from `main` | exists | `qcore-interchange` writes XMEML v4/v5, OTIO, EDL CMX 3600, `.qdproj`, `.prproj` |
| AAF and OMF export | `[D03 §5]`; `[D05 §9]` | missing | Not ordered; AAF is a large format |
| Export settings as a schema (`.epr`, 994 files, up to 53,647 `ExporterParam` tags in one) | `[D05 §2]` | missing | The `property_set` in ORDER 65 §4.3 is the intended carrier |
| Batch / queue export | `[D04 §3]` (`addDLToBatch`, `encodeProjectItem`, `exportToAME`); `[D04 §5]` (`com.adobe.dva.export.queue`) | deferred | Needs the encoder first |

## 5. Colour management

| Capability | Evidence | qcore status | Reason / note |
| --- | --- | --- | --- |
| Linear-light working pipeline with a colour control set | read from `main`; the dossier's analogue is `LUTEngine`/`ColorSpaceConverter` `[D06 §6]` | exists | `qcore-color`: 11 controls, 12 presets, three-run determinism, banding and daylight-locus tests |
| ACES 1.2 via OpenColorIO | `[D01 §2]` (429.8 MB of configs); `[D06 §6]`; `[D05 §5]` (63 `.spi1d`) | deferred | Optional adapter behind `colour_transform` (ORDER 65 §5.2); a mandatory 430 MB config cannot sit in a unit test |
| LUT files (`.spi1d`, `.spi3d`) applied to a clip | `[D05 §5]`; `[D06 §6]` | missing | The interchange model carries LUT paths (`lut_paths`); no evaluator was found in this read |
| HDR tone mapping and gamut compression | `[D06 §6]` (`ToneMapEngine`, `autoToneMapEnabled`, `autoInputGamutCompressionEnabled`) | missing | Not ordered |
| ICC profile handling for still images | not in the dossier; read from `main` | exists | `qcore-image` ICC handling (suite `ImageIcc`) |
| Colour presets carried with a project or clip | `[D06 §6]` (Lumetri presets); `[D04 §3]` (`applyLumetriPreset`) | partial | `qcore-color` JSON presets are carried on clips in `.qdproj` |

## 6. Audio

| Capability | Evidence | qcore status | Reason / note |
| --- | --- | --- | --- |
| Audio sample processing, mixing, metering | `[D06 §4]` (`dvaaudiotoolkit`, `audioprocessinglibrary`, `AudioRenderer`) | missing | No audio type anywhere in the engine |
| Essential Sound rules and classification | `[D06 §4]` (`essentialsound`, `essentialsound.ui`) | deferred | Needs the audio pipeline and `qcore-ml` |
| Speech to text | `[D06 §3]` (`MCSpeechToText`, `dvacaptioning`); `[D06 §4]` | deferred | `qcore-ml` |
| Audio effects (DVA set, VST3 host) | `[D01 §2]`; `[D03 §9]` | deferred | ORDER 65 §3.5 |

The dossier evidences no sample rate, channel layout or mixer model, so an audio design cannot be derived from it. That is a silence, not an omission in this table.

## 7. GPU acceleration

| Capability | Evidence | qcore status | Reason / note |
| --- | --- | --- | --- |
| GPU backend abstraction with device selection | `[D06 §2]` (`GPUSniffer.exe`, `GPUFoundation`, 162 importers) | deferred | ORDER 65 §5.4: D3D11 + HLSL only, after a dependency decision |
| CUDA, OpenCL, Vulkan-named, DirectML backends | `[D06 §2]` | deferred | Not planned for v1 at all |
| Precompiled shader cache (836 `.cso`, 267 PTX, 271 `.clz`) | `[D05 §6]`; `[D06 §2]` (113 MB) | missing | qcore compiles its own shaders when `qcore-gpu` starts |
| GPU path for effects | `[D03 §2]` (`xGPUFilterEntry`, 52) | deferred | Same as above |
| Hardware decode/encode | `[D06 §1]` (RED CUDA/OpenCL, ARRI CUDA/OpenCL) | deferred | `qcore-codec` first |

## 8. Machine learning

The dossier counts 57 models in 17 units `[D06 §3]`, all shipped as `.mlem` with metadata in `MLModels/model_metadata.json`.

| Capability | Evidence | qcore status | Reason / note |
| --- | --- | --- | --- |
| Inference runtime | `[D06 §3]` (`onnxruntime` 13.4 MB, `DirectML` 18.5 MB, `MLFoundation`) | deferred | `qcore-ml`, no trigger yet |
| Auto transcription, 18 languages | `[D06 §3]` (`AutoCaptioning`, 16 models; `SupportedLanguages.json`) | deferred |: |
| Speech enhancement, VAD, language detection, filler removal | `[D06 §3]` (`Speech Support`, 4 models) | deferred |: |
| Text and image embeddings | `[D06 §3]` (`AdditionalMLModels`, 12) | deferred |: |
| Fast masks / mattes | `[D06 §3]` (`FastMask`, 9) | deferred |: |
| Object removal / inpainting | `[D06 §3]` (`ImageInpainting`, 2) | deferred |: |
| Optical flow (retiming, stabilisation, motion blur) | `[D06 §3]`, `[D06 §5]` (`OpticalFlow.dll`, `TimeCarving.dll`) | deferred |: |
| Face, body and saliency detection; auto reframe; shot detection; auto tone | `[D06 §3]`, `[D06 §5]` | deferred |: |
| Lip sync | `[D06 §3]` (`MultilingualLipSync`, 2) | deferred |: |

## 9. Automation surfaces

| Capability | Evidence | qcore status | Reason / note |
| --- | --- | --- | --- |
| Scripting object model over the project and timeline | `[D04 §3]` (868 extracted ExtendScript symbols) | deferred | ORDER 65 §5.7: a JSON command surface over the existing IPC, not a JS object model |
| Undocumented "quick edit" DOM with direct timeline access | `[D04 §4]` (`ScriptLayerPProQE.dll`, ~492 symbols) | n/a | Not a model to copy: the dossier describes it as version-fragile |
| Modern panel host with native module bindings | `[D04 §5]` (UXP, 9 plugins, 20 declared native modules) | deferred | Follows the UI bridge contract, not before it |
| HTML/CEF panel host | `[D04 §6]` (CEP/CSXS 12, CEF 99.2.15) | n/a | Deliberately not copied; CEF 99 is a known attack surface `[D07 §3]` |
| Cross-application messaging | `[D04 §7]` (BridgeTalk, `premierepro-25.0`) | n/a | qcore's equivalent is its own IPC |
| Headless execution of a script file | `[D04 §2]` (`SL.ExecuteJSFile`, `--executescript`, `PProHeadless.exe`) | missing | A headless entry point is named in ORDER 65 §2.1 but not built |
| Command-line switches | `[D04 §8]` | n/a | The dossier hedges every one of them; nothing here is usable as a requirement |

## 10. Project files, templates, metadata and asset management

| Capability | Evidence | qcore status | Reason / note |
| --- | --- | --- | --- |
| Read and write a `.prproj` (gzip + XML object graph) | `[D05 §1]` | partial | `qcore-interchange` reads and writes, preserving unmodelled XML verbatim; ORDER 65 Stage E moves the reader onto the property model |
| Sequence presets (`.sqpreset`, 392 files, one `ClassID`, version 9) | `[D05 §3]` | missing | Fits the `property_set` schema in ORDER 65 §4.3 |
| Motion Graphics templates (`.mogrt`: ZIP with `definition.json` + inner ZIP project) | `[D05 §4]` | missing | Not ordered |
| Export/import settings (`.epr`) | `[D05 §2]` | missing | Not ordered |
| XMP metadata schemas for projects and files | `[D05 §10]` | missing | Not ordered |
| Content credentials (C2PA) | `[D02 §7]` | missing | Not ordered |
| Team projects (local hub server) | `[D02 §7]` | missing | Out of scope for v1 |
| Cloud review and asset panel (Frame.io) | `[D02 §7]` | missing | Out of scope for v1 |
| AAF, OMF interchange | `[D05 §9]` | missing | Not ordered |

## 11. Text and titles

| Capability | Evidence | qcore status | Reason / note |
| --- | --- | --- | --- |
| Text rendering, layout and type support | `[D06 §7]` (`TXT.dll` 6.9 MB, `TitleCG`, `TitleLayout`, `TitleRenderer`, `dvatypekit`) | missing | Not ordered |
| Titles as graphics templates rather than a legacy title object | `[D06 §7]`; `[D05 §4]` | missing | Not ordered |

## 12. Platform, diagnostics and security

| Capability | Evidence | qcore status | Reason / note |
| --- | --- | --- | --- |
| Crash capture and reporting | `[D01 §4]` (`crashpad_handler.exe`, `CRWindowsClientService.exe`, `dvacrashreporter`) | exists | `qcore-diagnostics`: crash handler, dump retention, report schema parity |
| Isolated worker process | `[D01 §4]` (`PProHeadless.exe`, `ImporterREDServer.exe`, `TeamProjectsLocalHub.exe` as separate processes) | exists | `qassimz-ipc-worker.exe` with Job Objects, signer verification and hardening gates |
| Binary hardening in shipped artifacts | `[D07 §4]` (no PDB, x64 only) | exists | CFG/CET gate on host, worker and crash-test binaries |
| Plugin sandboxing | `[D07 §3]` item 4: none | deferred | ORDER 65 §3.6, in-process v1 |
| Update mechanism | `[D01 §4]` (`dvaapprelauncher.exe`) | missing | The updater is a known gap, not part of this inventory's scope |

## Where the dossier is silent, for this inventory

- Performance: no throughput, latency or memory figure appears anywhere in the nine documents. Nothing here can be compared to qcore on speed.
- Undo/redo semantics, autosave, project versioning.
- Multicam, proxies as a workflow, and how a project relinks missing media.
- Audio at the type level: no sample format, no channel layout, no mixer.
- The ML models' input and output shapes.
- Any interactive editing gesture or UI behaviour: the survey is static, so the user-facing half of the product is not evidenced at all.

## Counts

89 capability rows: `exists` 13, `partial` 8, `missing` 30, `deferred` 33, `n/a` 5. Of the 33 deferred rows, the dominant blockers are `qcore-codec` (any video or audio encode/decode), `qcore-ml` (anything that infers), and `qcore-gpu` (anything that runs a shader). The 30 missing rows split into three groups: things no order covers yet (text, templates, XMP, AAF/OMF, C2PA, updater), things ORDER 65 builds (the property model, effect parameter metadata, plugin discovery), and things that are cheap and simply not scheduled (synthetic media, BMP/Targa/GIF encode).
