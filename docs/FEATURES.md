# Feature inventory: what the Premiere Pro 2025 dossier evidences, and where qcore stands

Reference inventory, not a plan. The plan is ORDER 65. This file answers one question per row: does the dossier show the capability exists in Premiere, and does qcore have it today?

Sources: the owner's static survey of Adobe Premiere Pro 2025 (25.1.0.73), nine documents plus a computed layer graph, delivered 2026-12-09. Citations are `[Dxx §n]` as in ORDER 65. qcore status is read from `main` at [`b8168db93f2ac2221558626d21cc51b76baa642a`](https://github.com/ahmedqassimtv-commits/qassimz-core/commit/b8168db93f2ac2221558626d21cc51b76baa642a). Evidence links pin code, tests and change-register records to that snapshot. Modules landed after that pin (qcore-audio, qcore-metadata, qcore-render, qcore-vector, qcore-livelink) are noted in the rows they change; the pin still governs every other row.

**Status values.** `exists` means a shipped qcore module does it today and a test suite covers it. `partial` means something in the tree does part of it, named in the row. `missing` means nothing in the tree does it. `deferred` means ORDER 65 explicitly places it after v1, with the trigger. `n/a` means the dossier does not evidence the capability at all.

**Evidence boundary.** A test link shows what the suite is written to check, not a new test run. CI and fixture evidence do not establish operation on an end user's device, compatibility with a commercial host, or visual output unless the row says how that was verified.

**Inference** is marked inline. Every other row is a fact from the cited section.

## 1. Editing and timeline

| Capability | Evidence | qcore status | Reason / note |
| --- | --- | --- | --- |
| Multi-track sequence with video and audio tracks | `[D05 §1]` (`VideoClipTrack`, track objects); `[D04 §3]` (`videoTracks`, `audioTracks`, `addTracks`) | partial | The interchange model carries sequences and typed video/audio tracks. The shared tick/timecode base now lives in `qcore-media`; no interactive editor or audio playback engine. Evidence: [InterchangeConstructs](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-interchange/tests/test_interchange_constructs.cpp); [MediaTime](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-media/tests/test_media_time.cpp); [REG-161](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L853); [REG-162](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L865) `qcore-media` now also carries `I420`/`NV12`/`UYVY` pixel formats and zero-allocation BT.709 limited-range YUV <-> RGBA8 conversion (`MediaYuv`; REG-219).. |
| Clip in/out points, start/end on a track | `[D05 §1]`; `[D04 §3]` (`createSubClip`, `convertImageSequencesToClips`) | partial | The interchange model carries clip positions; `qcore-doc` can change a clip tick property with undo and merge a drag into one command. No interactive trimming UI `qcore-interchange` now provides pure deterministic timeline evaluation at a tick `t` (clip active set, local/source ticks with in/out trim, ordered effects); no playback engine exists.. Evidence: [InterchangeConstructs](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-interchange/tests/test_interchange_constructs.cpp); [DocCommands](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-doc/tests/test_doc_commands.cpp); [REG-161](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L853); [REG-164](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L889); InterchangeEvaluator; REG-217.|
| Transitions between clips | `[D04 §3]` (`addTransition`); `[D05 §1]` | partial | `transition_ref` exists in the interchange model; no evaluator |
| Keyframed effect parameters | `[D05 §1]` (`IsTimeVarying`, `StartKeyframe*`) | partial | Typed properties and tick-indexed keyframe tracks, undoable editing commands, and `.prproj` keyframe import are on main. These tests do not prove playback evaluation or keyframed rendering. Evidence: [ProjectKeyframe](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-project/tests/test_project_keyframe.cpp); [DocCommands](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-doc/tests/test_doc_commands.cpp); [InterchangePrprojModel](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-interchange/tests/test_interchange_prproj_model.cpp); [REG-163](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L877); [REG-164](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L889); [REG-170](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1180). |
| Undo/redo history | dossier silent | exists | `qcore-doc` applies undo/redo to typed property edits, keyframe insertion/removal and clip moves; tests check exact reversal and drag coalescing. Evidence: [DocCommands](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-doc/tests/test_doc_commands.cpp); [REG-164](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L889). |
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
| Native video filters (`FilterMain`, 120 plugins) | `[D03 §2]` | partial | qcore's own native ABI hosts built-in exposure and the Halation sample. No Adobe `FilterMain` compatibility or equivalent catalogue. Evidence: [PluginBuiltin](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-plugin/tests/test_plugin_builtins.cpp); [PluginHalation](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-plugin/tests/test_plugin_halation.cpp); [REG-166](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L914); [REG-175](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1234). |
| After Effects effect ABI (`EffectMain` 149, `EffectMainExtra` 151, `EffectMainExtra2` 15) | `[D03 §2]` | partial | The `.aex` adapter reads module metadata without executing the plugin. Portable tests use synthetic fixtures; the register separately records local fixture tests, not execution or After Effects compatibility. Evidence: [AexDescribe](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-plugin/tests/test_aex_describe.cpp); [REG-169](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L934). |
| GPU filter entry point (`xGPUFilterEntry`, 52 plugins) | `[D03 §2]`; `[D06 §2]` | deferred | Waits on `qcore-gpu` (ORDER 65 §5.4) |
| Audio filters (DVA filter set, one VST3) | `[D01 §2]` (`dvaaudiofilters`, 84 files); `[D03 §9]` (`Radar.vst3`) | deferred | No audio pipeline exists at all (ORDER 65 §3.5) |
| Transmit / fullscreen / SRT output (`xTransmitEntry`, 6) | `[D03 §2]` | deferred | No playback surface |
| Project converters (AAF, ALE, FCPX, IMF, OTIO) | `[D03 §5]` | partial | The native interchange readers/writers remain; `.prproj` import now builds typed objects and reports dropped elements by tag and location. This is not Premiere-open compatibility; AAF and IMF remain missing. Evidence: [InterchangeConstructs](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-interchange/tests/test_interchange_constructs.cpp); [InterchangePrprojModel](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-interchange/tests/test_interchange_prproj_model.cpp); [REG-161](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L853); [REG-170](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1180). |
| Effect parameter metadata (control type, bounds, units, name) | `[D05 §1]` (`Param` fields); `[D05 §2]` (`.epr` `ExporterParam`) | exists | `qcore-project` carries typed property metadata; the C ABI declares effect parameter names, controls, bounds, defaults and units. Exposure and Halation exercise the ABI. Evidence: [ProjectProperty](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-project/tests/test_project_property.cpp); [PluginBuiltin](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-plugin/tests/test_plugin_builtins.cpp); [PluginHalation](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-plugin/tests/test_plugin_halation.cpp); [REG-163](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L877); [REG-166](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L914); [REG-175](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1234). |
| Built-in "fake" effects defined by data (`PresetEffects.xml`, 109 `<Effect>`) | `[D03 §6]` | missing | No equivalent catalogue |
| Colour controls as a built-in effect (11 controls, 12 presets) | read from `main`, not from the dossier | exists | The 11-control, 12-preset catalogue is separate from the newer native ABI: exposure is built in and Halation is a separate sample plugin. No claim that the complete colour catalogue is available as plugins. Evidence: [ColorTolerance](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-color/tests/test_color_tolerance.cpp); [PluginBuiltin](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-plugin/tests/test_plugin_builtins.cpp); [PluginHalation](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-plugin/tests/test_plugin_halation.cpp); [REG-161](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L853); [REG-166](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L914); [REG-175](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1234). |
| Plugin discovery by metadata before load | `[D03 §2]` (`PluginDataEntryFunction` 393, no `PiPL` anywhere) | partial | The native registry scans plugin files and checks metadata before using class entry points, but it opens the native module first. The `.aex` metadata reader is a separate non-executing path. Evidence: [PluginRegistry](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-plugin/tests/test_plugin_registry.cpp); [PluginLoader](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-plugin/tests/test_plugin_loader.cpp); [AexDescribe](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-plugin/tests/test_aex_describe.cpp); [REG-166](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L914); [REG-169](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L934). |
| Plugin isolation / sandbox | `[D07 §3]` item 4: plugins run in-process with none | deferred | In-process in v1, with the mitigations in ORDER 65 §3.6 |

## 3. Import

Adobe ships 39 importers `[D03 §3]`. Grouped by what qcore does with them today.

| Capability | Evidence | qcore status | Reason / note |
| --- | --- | --- | --- |
| Still images: PNG, JPEG, TIFF | `[D03 §3]` (`ImporterPNG`, `ImporterJPEG`, `ImporterTiff`) | exists | The canonical decode layer supports PNG/JPEG/TIFF. The TIFF export path now rejects a nonnumeric preserved tag ID; this does not establish every TIFF decode variant. Evidence: [ImagePng](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-image/tests/test_image_png.cpp); [ImageJpeg](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-image/tests/test_image_jpeg.cpp); [ImageTiff](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-image/tests/test_image_tiff.cpp); [REG-160](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L91); [REG-167](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1158). |
| Still images: BMP, GIF first frame, multi-still | `[D03 §3]` (`ImporterGraphics`, `ImporterMultiStill`) | partial | No suite named for BMP or GIF exists in this read of the tree; the decoders may live inside `ImageDecode`/`ImagePixel`. Unverified, not confirmed |
| Layered documents: PSD | `[D03 §3]` (`ImporterPhotoshopProxy`) | exists | PSD reader with layered access and a flattened composite. The PSD export path now rejects a nonnumeric preserved resource ID. Evidence: [ImagePsd](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-image/tests/test_image_psd.cpp); [ImageDecode](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-image/tests/test_image_decode.cpp); [REG-160](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L91); [REG-167](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1158). |
| Vector: SVG | `[D03 §3]` (`ImporterSVG`) | exists | The rasterizer handles the supported subset. It rejects incomplete or unbalanced trees before rasterizing and bounds huge coordinates. Evidence: [ImageSvg](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-image/tests/test_image_svg.cpp); [REG-167](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1158); [REG-168](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1169); [REG-174](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1223). |
| Illustrator: AI, EPS | `[D03 §3]` (`ImporterAIEPS`) | missing | No reader |
| WebP, Krita, XCF, OpenRaster, Paint.NET, PDF | not in the dossier's 39 importer names | exists | Native readers for these formats, within their supported subsets. WebP reference tests compare fixtures to libwebp 1.6.0, including real photos and coefficient wrapping; parser fixes add malformed/truncated input handling. No claim about Premiere's WebP route. Evidence: [ImageWebpReference](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-image/tests/test_image_webp_reference.cpp); [ImageKraXcf](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-image/tests/test_image_kra_xcf.cpp); [ImageOraPdn](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-image/tests/test_image_ora_pdn.cpp); [ImagePdf](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-image/tests/test_image_pdf.cpp); [REG-160](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L91); [REG-167](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1158); [REG-168](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1169); [REG-172](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1202); [REG-176](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1245). |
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
| Project interchange export: XMEML, OTIO, EDL, `.prproj`, `.qdproj` | `[D03 §5]` for the converter list; qcore's own writers read from `main` | exists | Writers are present. `.prproj` still uses the preserved-XML path after the model reader landed; export status here means repo behavior, not verified import into Premiere. Evidence: [InterchangeConstructs](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-interchange/tests/test_interchange_constructs.cpp); [InterchangePrproj](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-interchange/tests/test_interchange_prproj.cpp); [REG-161](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L853); [REG-170](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1180). |
| AAF and OMF export | `[D03 §5]`; `[D05 §9]` | missing | Not ordered; AAF is a large format |
| Export settings as a schema (`.epr`, 994 files, up to 53,647 `ExporterParam` tags in one) | `[D05 §2]` | partial | Generic typed `property_set` now exists; no `.epr` schema mapping or reader. Evidence for the carrier only: [ProjectProperty](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-project/tests/test_project_property.cpp); [REG-163](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L877). |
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
| Audio sample processing, mixing, metering | `[D06 §4]` (`dvaaudiotoolkit`, `audioprocessinglibrary`, `AudioRenderer`) | partial | Landed after the pin: `qcore-audio` Stage A (REG-190) carries sample formats, channel layouts, buffers, the f32 mix bus and metering. No codec, file I/O or device yet |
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
| Modern panel host with native module bindings | `[D04 §5]` (UXP, 9 plugins, 20 declared native modules) | partial | qcore's WebView2 bridge and the FontDraft panel have working native routes, not UXP compatibility. Windows CI host tests check mapped navigation and matching bridge replies; that is not proof the distributed app rendered on the owner's PC. Evidence: [Host tests](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-host/tests/test_worker_supervisor.cpp); [FontsBridge](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/apps/fontdraft/tests/test_fonts_bridge.cpp); [REG-179](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1278); [REG-180](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1289); [REG-188](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1390); [REG-189](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1402). |
| HTML/CEF panel host | `[D04 §6]` (CEP/CSXS 12, CEF 99.2.15) | n/a | Deliberately not copied; CEF 99 is a known attack surface `[D07 §3]` |
| Cross-application messaging | `[D04 §7]` (BridgeTalk, `premierepro-25.0`) | n/a | qcore's equivalent is its own IPC |
| Headless execution of a script file | `[D04 §2]` (`SL.ExecuteJSFile`, `--executescript`, `PProHeadless.exe`) | missing | A headless entry point is named in ORDER 65 §2.1 but not built |
| Command-line switches | `[D04 §8]` | n/a | The dossier hedges every one of them; nothing here is usable as a requirement |

## 10. Project files, templates, metadata and asset management

| Capability | Evidence | qcore status | Reason / note |
| --- | --- | --- | --- |
| Read and write a `.prproj` (gzip + XML object graph) | `[D05 §1]` | partial | The reader builds typed objects, properties and keyframe tracks and reports unsupported elements. The writer still patches preserved XML rather than writing from that model. Repo fixture round trips do not prove that Premiere opens the output. Evidence: [InterchangePrprojModel](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-interchange/tests/test_interchange_prproj_model.cpp); [InterchangePrproj](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-interchange/tests/test_interchange_prproj.cpp); [REG-161](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L853); [REG-170](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1180). |
| Sequence presets (`.sqpreset`, 392 files, one `ClassID`, version 9) | `[D05 §3]` | missing | The generic property model has landed, but it does not parse `.sqpreset`. Evidence for the carrier only: [ProjectProperty](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-project/tests/test_project_property.cpp); [REG-163](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L877). |
| Motion Graphics templates (`.mogrt`: ZIP with `definition.json` + inner ZIP project) | `[D05 §4]` | missing | Not ordered |
| Export/import settings (`.epr`) | `[D05 §2]` | missing | Not ordered |
| XMP metadata schemas for projects and files | `[D05 §10]` | partial | Landed after the pin: `qcore-metadata` Stage A (REG-208) carries the shared XMP-class packet (rating, color label, deduplicated keywords, namespaced properties, JSON round-trip). No XMP/XML serialisation or file embedding yet |
| Content credentials (C2PA) | `[D02 §7]` | missing | Not ordered |
| Team projects (local hub server) | `[D02 §7]` | missing | Out of scope for v1 |
| Cloud review and asset panel (Frame.io) | `[D02 §7]` | missing | Out of scope for v1 |
| AAF, OMF interchange | `[D05 §9]` | missing | Not ordered |

## 11. Text and titles

| Capability | Evidence | qcore status | Reason / note |
| --- | --- | --- | --- |
| Text rendering, layout and type support | `[D06 §7]` (`TXT.dll` 6.9 MB, `TitleCG`, `TitleLayout`, `TitleRenderer`, `dvatypekit`) | partial | `qcore-fonts` provides a font-library index, paging and storage; FontDraft has a library panel and activation path. This does not provide native document text layout or rendering. Bridge and staging are covered by repo tests; a desktop render is not inferred. Evidence: [FontsIndex and FontsPaging](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/engine/qcore-fonts/tests/test_fonts_index.cpp); [FontsBridge](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/apps/fontdraft/tests/test_fonts_bridge.cpp); [UiStaging](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/apps/fontdraft/tests/test_ui_staging.cpp); [REG-178](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1267); [REG-179](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1278); [REG-181](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1300); [REG-188](https://github.com/ahmedqassimtv-commits/qassimz-core/blob/b8168db93f2ac2221558626d21cc51b76baa642a/docs/ENGINE_CHANGE_REGISTER.md#L1390). |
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

89 capability rows: `exists` 14, `partial` 15, `missing` 25, `deferred` 30, `n/a` 5. These are row counts, not a readiness score.
