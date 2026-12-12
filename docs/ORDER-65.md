# ORDER 65: qcore's target architecture, read from a static map of Premiere Pro 2025

Repository: github.com/ahmedqassimtv-commits/qassimz-core
Base: `main` at `1dac5e4a6e6e88e0c79b0e5303b45a0e111f5b8a` (merge of PR #106, CI run 48176772699, 17 of 17 jobs green). Check the head of `main` before you start; if it has moved, read the new commits first and say so in the pull request.
Written 2026-12-09 from the owner's dossier (delivered 01:48 EET) and from reads of `main` at the ref above.

The dossier is a static reverse-engineering survey of Adobe Premiere Pro 2025 (25.1.0.73), Windows x64, written by the owner: nine markdown documents and one computed layer graph. It ran no disassembly, no dynamic analysis and no license work. Every claim in this order that comes from it carries the document and the section, for example `[D02 §2]`.

## 0. How to read this order

Three markers, used strictly:

- **Fact.** Stated in the dossier at the cited section, or read from `main` at the ref above. No marker word needed; the citation is the marker.
- **Inference.** My reading of those facts. Every one starts with the word *Inference:* and names what would falsify it. An inference is a proposal, not a requirement you may treat as observed behaviour.
- **The dossier is silent.** Nothing in the nine documents covers it. Where this order still needs a value, it says so and does not invent one.

Nothing in this order may be justified by "Premiere does it this way". Premiere is evidence about one design that shipped at scale, not a specification qcore must match. Where this order follows Adobe's shape it is because the shape solves a problem qcore has, and the reason is written down.

### The dossier, by document

| Ref | Document | What it is authoritative for |
| --- | --- | --- |
| D00 | index (`00-README`) | Package data: 15,850 files, 4.39 GB, 1,101 PE files examined, dominant build date 2024-11-19, MSVC 14.38 |
| D01 | `01-install-map.md` | Folder inventory, extension census, executables, `AMT/application.xml` fields |
| D02 | `02-architecture.md` | Layer depths over 7,463 import edges, module centrality, boot sequence |
| D03 | `03-plugins.md` | Plugin families, entry-point counts, host discovery, MediaIO, AE internals |
| D04 | `04-scripting.md` | ExtendScript, QE DOM, UXP, CEP/CSXS, BridgeTalk, command-line switches |
| D05 | `05-formats.md` | `.prproj`, `.epr`, `.sqpreset`, `.mogrt`, `.spi1d`, PTX/CSO, `.eve`, workspace XML, XMP |
| D06 | `06-media-ml.md` | Codec stack, Mercury GPU path, ML models, audio, colour, text |
| D07 | `07-integrity.md` | Authenticode results, the six non-matching binaries, security notes, limits |
| D08 | `08-methodology.md` | Tools, data files, reproducibility, explicit limits |
| DJ | `layers.json` (computed) | 236 reachable modules, 853 not statically reachable, modules per depth 0-6 |

## 1. What the dossier establishes, as facts

These are the load-bearing facts this order is built on. Nothing here is an inference.

**The executable is thin and the framework is the system.** `Adobe Premiere Pro.exe` is 7.6 MB and imports from 14 libraries; `dvacore.dll` alone is imported by 576 binaries, then `dvamediatypes` 199, `VideoFrame` 191, `dvaui` 191, `GPUFoundation` 162, `dvaappsupport` 144, `Backend` 93 `[D01 §4][D02 §2]`. Boot is: exe loads `dvacore`, which loads `dvaappsupport`, then `prm` registers plugin types, then `Frontend`, then `Backend`/`Mezzanine`, then scripting hosts, then the UXP and CEP hosts `[D02 §4]`.

**Reachability and centrality are different numbers.** Starting from the exe and following 7,463 import edges reaches 236 modules at depths 0-6; 853 modules are never reached statically because they are loaded on demand `[D02 §1][D02 §6]`. The centrality counts above are counts over import tables, not over the reachable subgraph.

**Two very large logic modules carry the product.** `Backend.dll` 33.3 MB with 3,515 exports, `Mezzanine.dll` 29.0 MB with 3,700, `dvaui.dll` 34.3 MB with 8,192 `[D02 §3]`.

**Plugins are four ABI families loaded by discovery, not by static import.** `.prm` (Premiere native), `.aex` (After Effects), `.8BX/.8BF/.8BI` (Photoshop), `.vst3` (audio) `[D03 §1]`. Entry-point families and counts: `PluginDataEntryFunction` 393, `PluginDataEntryFunction2` 76, `EffectMainExtra` 151, `EffectMain` 149, `EffectMainExtra2` 15, `FilterMain` 120, `MainEntry` 76, `xGPUFilterEntry` 52, `xImportEntry` 39, `xSDKExport` 23, `xTransmitEntry` 6, `xProjectConverterEntry` 5 (+1 AAF variant), `xPlayEntry`/`xRendererEntry` 1/1 `[D03 §2]`.

**Discovery is metadata-first.** `prm.dll` scans `PlugIns/`, registers every file that exports the expected entry point, and calls `PluginDataEntryFunction` to read metadata before the module is loaded. No `.aex` in the set carries a `PiPL` resource; the metadata entry replaced it `[D03 §2][D03 §7]`.

**Project files are a flattened object graph, not a tree.** `.prproj` is gzip over XML rooted at `PremiereData Version="3"`. One template sample holds 1,065 first-level objects of 40 classes and 534 distinct tags, with two reference styles living side by side: numeric `ObjectID`/`ObjectRef` and GUID `ObjectUID`/`ObjectURef`. Stable `ClassID` GUIDs exist per class (e.g. `Sequence` `6a15d903-8739-11d5-af2d-9b7855ad8974`) `[D05 §1]`.

**The property is the unit of the model.** A `Component` owns `Params`; each `Param` carries `ParameterID`, `ParameterControlType`, `Name`, `IsTimeVarying`, `StartKeyframe`, `StartKeyframePosition`, `StartKeyframeValue`, `LowerBound`, `UpperBound`, `UnitsString` `[D05 §1]`. Binary values are base64 with a `BinaryHash` attribute, and that pattern appears 1,784 times in the templates `[D05 §1]`.

**Colour management is OCIO with an ACES 1.2 config.** 100 files under `OpenColorIO-Configs`, 63 `.spi1d` LUTs in the ACES 1.2 config, plus `ColorSpaceConverter`, `LUTEngine`, `LUTManager`, `ToneMapEngine`, `ocioapiprovider` `[D01 §2][D05 §5][D06 §6]`.

**The GPU path is five backends behind one abstraction.** `GPUSniffer.exe` chooses; `GPUFoundation` abstracts; the backends are CUDA (with two runtimes, 10.1 and 11.0), D3D11 with HLSL, OpenCL, a Vulkan-named abstraction, and DirectML for ML `[D06 §2]`. Shaders ship precompiled: 267 PTX, 271 `.clz`, 268 HLSL folders, 836 `.cso` `[D05 §6]`.

**The codec stack is multi-vendor.** MainConcept for AVC/HEVC/MPEG family, FFmpeg (`avcodec-59`, `avformat-59`, `avutil-57`) as plain DLLs, plus RED, ARRI, Sony, ProRes, DNxHR, CineForm, Kakadu, OpenEXR `[D06 §1]`. New formats arrive as a `.prm` importer/exporter plus a decoder library `[D06 §1]`.

**Automation is four parallel surfaces.** ExtendScript (868 extracted symbols in `ScriptLayerPPro*.dll`), QE DOM (`ScriptLayerPProQE.dll`, ~492 symbols, undocumented and version-fragile), UXP (9 plugins declaring 20 native modules), CEP/CSXS on CEF 99.2.15 `[D04 §1-§6]`.

**Plugins run in-process with no sandbox**, and 6 of 1,101 binaries do not match Adobe's signature: `dvaappsupport.dll`, `dynamic-torqnative.dll`, `lec.dll`, `Registration.dll`, `RuntimeInstaller.dll`, `SweetPeaSupport.dll`, several with a `.bak` beside them `[D07 §1-§3]`.

## 2. The target: qcore as L0-L5

qcore already has twelve engine modules plus two executables. This section does not rename anything and does not add a module without naming the layer it fills. It states what each layer owns, in qcore's own names, and the evidence from the dossier that the split is the right one.

### 2.1 The layer table

| Layer | qcore modules | Owns | Adobe analogue, and the evidence |
| --- | --- | --- | --- |
| **L0 process shell** | `apps/qassimz-host` (`qassimz-host.exe`), `qassimz-ipc-worker.exe`, a headless entry when one is needed | Entry point, window and WebView2 creation, process lifetime, nothing reusable and nothing testable outside a running process | `Adobe Premiere Pro.exe` 7.6 MB importing 14 libraries, plus `PProHeadless.exe` 214 KB `[D01 §4]`. The thin exe is the fact; the boot sequence is that the exe loads the framework and the framework loads everything else `[D02 §4]` |
| **L1 foundation** | `qcore-base` (types, `result`/error model, module registry), `qcore-logging`, `qcore-json`, `qcore-diagnostics` | Everything with no dependency beyond the standard library and the OS: values, errors, identity of modules, log, crash, JSON | `dvacore` imported by 576 binaries, `ASLFoundation` 154, `U` 145 `[D02 §2]`. One registry every module registers with, rather than a link graph `[D02 §4]` |
| **L2 platform services** | `qcore-ipc`, `qcore-storage`, `qcore-security` | Crossing a process boundary, surviving a reboot, proving who is on the other end | `dynamiclinkmanager.exe` + `PProDynamicLinkServer.dll` as a separate process `[D02 §7]`; `TeamProjectsLocalHub.exe` as a local server `[D02 §7]`; `dvaappsupport` 144 for preferences and paths `[D02 §2]` |
| **L3 media and document core** | `qcore-media` (new), `qcore-image`, `qcore-color`, `qcore-doc`, `qcore-project` (new), `qcore-interchange` | Pixels, ticks, typed properties, sequences, and the file formats that are documents rather than media | `dvamediatypes` 199 and `VideoFrame` 191 `[D02 §2]`; `Backend.dll` as the project and editing engine, 33.3 MB and 3,515 exports `[D02 §3]`; the `.prproj` property model `[D05 §1]` |
| **L4 hosts** | `qcore-host` (UI bridge, worker supervision), `qcore-plugin` (new: registry, ABI, lifecycle) | Turning a foreign artifact into a participant: a web page behind a message bridge, a third-party DLL behind a versioned ABI | `ImporterHost` 650 exports, `ExporterHost` 45, `VideoFilterHost`, `AudioFilterHost`, `TransmitHost`, `PlayerHost`, `dvaaudiopluginhost` `[D03 §7]`; `prm.dll` discovery and metadata-before-load `[D03 §2][D03 §7]`; `dvauxphost` and `csxsmanager` for the web surfaces `[D02 §4]` |
| **L5 backends** | `qcore-codec` (new), `qcore-gpu` (new, deferred), `qcore-ml` (deferred) | The platform-specific heavy lifting behind one narrow interface each: decode and encode, GPU submission, model inference | The codec stack as separate vendor libraries behind `CodecSupport`/`MCSupport` `[D06 §1]`; `GPUFoundation` 162 with five backends behind `GPUSniffer` `[D06 §2]`; `onnxruntime` + `DirectML` + `MLFoundation` `[D06 §3]` |

### 2.2 The dependency rule

A module may include a module at a lower layer, or one at the same layer when the same-layer dependency is named in this order. Never a higher one. One same-layer dependency is named here as of 2026-12-12: **`qcore-doc` includes `qcore-interchange`**, because the nine timeline verbs (insert, overwrite, lift, extract, ripple, roll, slip, slide, razor) are operations on a sequence and its tracks, and `qcore-doc`'s `timeline_edit` command applies one of them and swaps the track. The edge runs one way only - `qcore-interchange` includes nothing from `qcore-doc`, and its CMake says so. L1 knows no module name as a type; it knows names as strings, because the registry is what resolves them.

*Inference:* qcore's current twelve modules already sit in this shape except for three gaps: there is no L3 module that owns media types and time, there is no L4 module that owns a plugin boundary, and there is no L5 module that owns codecs. The three new modules in the table above are exactly those gaps. This is falsified if `qcore-image` or `qcore-interchange` already carries a media-type header that a frame or a tick belongs in.

### 2.3 Why L3 is one layer and not three

Adobe's evidence is that the object model, the project model and the media types are not separable in practice: `dvaui` imports `dvascripting` directly and exports 8,192 symbols, which is why the dossier concludes there is no hard boundary between the UI and the logic `[D02 §3]`. That is the failure mode, not the model. qcore keeps them in one layer but in separate modules with separate headers, so the boundary exists as a compile-time fact even when one team owns all three.

*Inference:* if `qcore-doc` grew to import `qcore-host`, the layer rule would catch it at review; in Adobe's tree nothing would catch it. The rule is the deliverable here, not the box.

### 2.4 What L0 must not do

L0 may not own a policy decision. Window size, default workspace and "what opens on start" are L4 concerns. The evidence for insisting on this: Adobe's exe is 7.6 MB, and the product's behaviour still lives in modules that can be tested without a window `[D01 §4]`. Any behaviour that cannot be tested without a window is a behaviour that will not be tested.

## 3. The plugin host

### 3.1 What Adobe actually hosts, as facts

Four ABI families coexist: `.prm` native, `.aex` After Effects, `.8BX/.8BF/.8BI` Photoshop, `.vst3` audio `[D03 §1]`. The families are not variations of one interface; each has its own entry-point name, its own host DLL and its own metadata mechanism:

- Importers export `xImportEntry` (39 files) and are managed by `ImporterHost` (4.3 MB, 650 exports) `[D03 §2][D03 §7]`.
- Exporters export `xSDKExport` (23) under `ExporterHost` (45 exports), with `.epr` settings translated by `ExportSettings` and `EncoderHost` `[D03 §4][D03 §7]`.
- Transmit and player are separate one-off hosts: `xTransmitEntry` 6, `xPlayEntry` and `xRendererEntry` 1 each `[D03 §2][D03 §7]`.
- After Effects effects export `EffectMain` (149), `EffectMainExtra` (151), `EffectMainExtra2` (15) and optionally `xGPUFilterEntry` (52), hosted by `PF.dll` `[D03 §1-§2]`.
- Metadata comes first: `PluginDataEntryFunction` in 393 files, `PluginDataEntryFunction2` in 76, and no `PiPL` resource anywhere in the 477 `.aex` files `[D03 §2]`.

*Inference:* the reason a metadata entry precedes the load is that a host must be able to refuse a plugin without executing its code, and must be able to list what is installed without loading it. This is falsified if any host in `[D03 §7]` can enumerate plugins without calling `PluginDataEntryFunction` first.

### 3.2 The decision: one ABI, two classes in v1

qcore hosts **one** ABI with a class field, not four families. In v1 the classes are:

1. **Importer**: a format qcore does not decode natively.
2. **Video effect**: a per-frame transform with declared parameters.

Everything else waits, and section 3.5 says why. A single ABI with a class discriminator is what makes the registry, the versioning, the refusal path and the tests one thing instead of four.

### 3.3 Selector and resolution mechanism

Discovery is directory scan plus a static built-in list, in this order, deterministically:

1. **Built-ins first.** The importers and effects qcore ships (still decoders from `qcore-image`, colour controls from `qcore-color`) register through the same registry as third-party ones, with a built-in flag. A built-in cannot be overridden by a file on disk with the same id; the collision is a load-time refusal.
2. **Directory scan.** Every `*.qplug.dll` in the plugin directory, sorted by filename, case-insensitive, so two machines with the same files load in the same order. *Inference:* the extension and the directory name are new; the dossier supports only that Adobe uses a `PlugIns/` tree and `LoadLibrary` `[D02 §6]`.

Resolution of one file:

1. `LoadLibraryExW` with `LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS`, so a plugin's own sibling DLLs resolve inside its directory and never from the process directory or `PATH`.
2. `GetProcAddress("qcore_plugin_metadata")` first. Missing means refuse and unload: no other export is looked up.
3. Read `struct_size` and `abi_major` from the metadata. Refuse if `struct_size` is smaller than the v1 struct, if `abi_major` is not 1, or if `id` is empty, duplicated or colliding with a built-in.
4. Only then `GetProcAddress` the class entry point named by the class mask.
5. Record in the log: path, file hash, id, version, class, ABI. A plugin that loads is a line in the log, always.

*Inference:* the metadata-before-entry-point order and the size-plus-major version handshake are the two cheapest defences against a plugin built for a different qcore, and both are visible in Adobe's design `[D03 §2]`. This is falsified if a v1 plugin can be loaded without the host reading its metadata first.

### 3.4 The minimal v1 ABI surface: what a third-party compiles against

Exactly one public header: `engine/qcore-plugin/include/qcore/plugin/api.h`. C linkage, POD structs only, no C++ types, no exceptions, no STL containers in any signature, no callbacks into the host in v1. A plugin is a DLL that includes this header and nothing else from qcore.

| Element | v1 contents |
| --- | --- |
| `qcore_plugin_metadata_v1` | `uint32_t struct_size`, `uint32_t abi_major`, `uint32_t abi_minor`, `const char* id`, `const char* name`, `const char* version`, `uint32_t class_mask`, `uint32_t flags` |
| Export `qcore_plugin_metadata` | `const qcore_plugin_metadata_v1* qcore_plugin_metadata(void)` |
| Importer entry `qcore_plugin_import` | `probe(const uint8_t* head, size_t head_len)` returning a confidence enum; `open(handle, const uint8_t* head, size_t head_len)`; `read_frame(handle, frame_desc* out)`; `close(handle)`. `head_len` never exceeds 65536, the same bound `qcore-image` uses for identification |
| Video effect entry `qcore_plugin_effect_video` | `describe(param_def* out, uint32_t* count)`; `render(const frame_desc* in, frame_desc* out, const double* params, uint32_t param_count)` |
| `frame_desc` | `uint32_t width, height, stride; uint32_t format; uint8_t* data; size_t data_bytes`. Formats in v1: 8-bit RGBA and 16-bit RGBA only |
| `param_def` | `uint32_t id; uint32_t control; double min, max, def; const char* name; const char* units` |
| Allocator | The host passes an `alloc`/`free` pair in the open/render call; a plugin may not call `malloc` across the boundary and the host owns every output buffer |
| Errors | `int32_t` return, 0 for success, negative for refusal, with the meaning of each code in the header comment. No exception may cross the boundary and none may be thrown inside `render` |

Threading contract, stated in the header: `probe` is called concurrently and must be reentrant and cheap; `render` is called on any one worker thread, never twice at once for the same instance; `describe` is called once before any `render` and may allocate.

Error-code range: `qcore-plugin` takes the next free range in the table in `docs/ENGINE_API.md` and adds its row in the same pull request. No new range is invented here.

### 3.5 What waits, and what would unblock it

| Class | Waits for | Why |
| --- | --- | --- |
| Exporter | `qcore-codec` (L5) | There is no encoder in the tree, so an exporter ABI would be an interface with no implementation and no test. Adobe's exporter path is a settings translation layer over `EncoderHost` `[D03 §4]`; the settings layer is meaningless before the encoder |
| Audio effect | an audio pipeline | qcore has no audio anywhere: no sample format, no mixer, no timeline audio. An audio-effect ABI now would fix a buffer layout before anything knows what it needs |
| Player / transmit | a display path | `PlayerHost` exists in Adobe to run MediaCore playback `[D03 §7]`; qcore has no playback engine and no fullscreen surface |
| Project converter | nothing; do not build it | qcore-interchange reads XMEML, OTIO, FCPXML, EDL, `.fcproj`, `.prproj` and writes most of them natively. A converter plugin class would duplicate a module that already exists and is tested |
| GPU entry point | `qcore-gpu` | The GPU stage is blocked on a dependency decision, recorded in ORDER 64 Stage 5. An entry point before the backend exists cannot be tested |
| Parameter UI, custom panels | the L4 UI bridge contract | v1 effects declare parameters as data; the host draws them. A plugin that draws its own UI is a second host boundary and is not in this order |

### 3.6 Isolation: in-process in v1, and the risk stated

Adobe loads `.aex` and `.prm` inside the process with no sandbox, and the dossier lists that as a security risk `[D07 §3]`. qcore's decision for v1: **in-process**, because a cross-process plugin ABI is a much larger design (shared memory frames, an IPC round trip per frame) and stabilising the ABI comes first.

Three mitigations are not optional in v1:

1. A plugin is never loaded because a document mentions it. Opening a project never loads code.
2. Every load is logged with the file hash, and the host's existing hardening (CFG/CET in the shipped binaries) covers the loaded module's address space as far as the loader allows.
3. A plugin that throws, or that returns an error, is unloaded and its instance destroyed; the document keeps the last good state, and the failure is a named error, not a crash.

*Inference:* out-of-process isolation becomes worth its cost when a plugin crash is a data-loss event or when plugins become revocable without a restart. Both are post-v1 concerns, and the trigger should be written down when the first third-party plugin exists, not now.

## 4. The property and project model

### 4.1 What `.prproj` is, as facts

The container is gzip over XML rooted at `PremiereData Version="3"`. The model is a flattened object graph with references, not a nested tree: one template sample has 1,065 first-level objects of 40 classes and 534 distinct tags, with two reference styles side by side, numeric `ObjectID`/`ObjectRef` and GUID `ObjectUID`/`ObjectURef`, and stable per-class `ClassID` GUIDs `[D05 §1]`. The most repeated tags in the sample are `Column*` (12,760), `Name`, `Param`, `VideoComponentParam` (8,548), `Component`, `Node` `[D05 §1]`.

The unit of the model is the parameter: a `Component` owns `Params`, and each `Param` carries `ParameterID`, `ParameterControlType`, `Name`, `IsTimeVarying`, `StartKeyframe`, `StartKeyframePosition`, `StartKeyframeValue`, `LowerBound`, `UpperBound`, `UnitsString` `[D05 §1]`. Values can be base64 blobs with a `BinaryHash` attribute, a pattern that appears 1,784 times in the templates, so a reader that only handles text is wrong `[D05 §1]`.

The dossier is silent on: how keyframes other than the first are stored, how interpolation between keyframes is encoded, what `ParameterControlType` values exist, and what the numeric `ObjectRef` and GUID `ObjectURef` styles mean when they disagree. Those four questions must be answered from files, not from this order.

### 4.2 What qcore has today, as facts read at `main`

- `qcore-interchange/include/qcore/interchange/model.hpp` already carries an integer-tick model: `kTicksPerSecond = 254016000000` documented as Premiere-compatible, `rational_rate{num, den}`, `frames_to_ticks`/`ticks_to_frames`, `media_ref`, `effect_ref` with `effect_param_ref{name, double value}`, `clip_item` with start/end/in/out ticks, `track` with a video/audio kind, `sequence` with fps and markers, `bin`, and `timeline_project` with an `import_report` of understood and dropped findings.
- The same struct keeps `preserved_prproj_xml`: the original uncompressed XML, so `write_prproj()` can edit in place without losing classes or blobs it does not model. That is an honest fallback and it is also the admission that the model is incomplete.
- `qcore-doc` has `undo_stack` and `command` and nothing else: its public headers are `command.hpp`, `stack.hpp`, `errors.hpp`. There is no property type, no keyframe, no object identity table in the module.

So the property tree does not exist. What exists is a flattened interchange model, an undo mechanism with no model to undo on, and a byte-preserving `.prproj` passthrough.

### 4.3 The mapping

| Adobe element `[D05 §1]` | qcore type | Where it lives |
| --- | --- | --- |
| `ObjectID` / `ObjectRef` (numeric) | dense index into an object table, `object_ref` variant kind `numeric` | `qcore-project` |
| `ObjectUID` / `ObjectURef` (GUID) | 16-byte key into a second index over the same table, kind `guid` | `qcore-project` |
| `ClassID` | `class_id` as 16 bytes, compared byte-wise; observed values are data, not constants to hard-code in a header | `qcore-project` |
| `Component` | `component`: a `property_set` plus a `class_id` | `qcore-project` |
| `Param` with `ParameterID`, `ParameterControlType`, `LowerBound`, `UpperBound`, `UnitsString` | `property_def` + `property_value`, keyed by a stable `property_id` | `qcore-project` |
| `IsTimeVarying`, `StartKeyframePosition`, `StartKeyframeValue` | `keyframe_track` of `{ticks, value, interpolation}`; presence of a track means time-varying | `qcore-project` |
| base64 value with `BinaryHash` | `blob_value{bytes, hash}` kept verbatim; never decoded unless a class claims it | `qcore-project` |
| `Sequence`, `VideoClipTrack`, `MasterClip`, `ClipProjectItem`, `BinProjectItem` | the existing `sequence`, `track`, `clip_item`, `bin`, `media_ref` | `qcore-interchange` today, aliased into the project model |
| `.epr` `ExporterParam` tree `[D05 §2]` | the same `property_set`, different schema id | `qcore-project`, used by the exporter stage later |
| `.sqpreset` fields `[D05 §3]` | a `property_set` with a schema id, one `ClassID` for all presets, version 9 | `qcore-project` |

*Inference:* one property mechanism serves project parameters, export settings and sequence presets, because all three are the same shape in the dossier: a flat set of typed values with bounds and units, identified by a stable id. This is falsified if `.epr` or `.sqpreset` turns out to need something a project parameter cannot express; the dossier shows only identifiers, control types, bounds, containers and a few embedded JSON fields `[D05 §2-§3]`, so embedded JSON must be representable as a string property, not as a typed tree.

### 4.4 What must change in qcore, in order

1. **`qcore-project` (new, L3).** `property_id`, `property_value` (double, int64, bool, string, point2, colour4, blob, none), `property_def` (control type, bounds, units, time-varying flag), `property_set` with stable iteration order, `keyframe_track`, `object_table` with the two reference kinds and a `resolve` that returns a named error for a dangling reference, `class_id`. No file I/O, no UI, no JSON in this module.
2. **`qcore-doc` commands over the model.** `set_property`, `add_keyframe`, `remove_keyframe`, `move_clip` as `command` subclasses, so undo is exact on the model instead of on raw XML. The existing stack already guarantees atomicity and invertibility; the commands must honour that contract or the stack's guarantees are void `[command.hpp contract]`.
3. **`qcore-interchange` writes into the model.** The `.prproj` reader produces `qcore-project` objects, and every element it does not model is recorded in `import_report::dropped` with its tag and its location. `preserved_prproj_xml` stays only until the writer is modelled; the moment the writer edits the model rather than the XML, the preserved copy must go, because two sources of truth for one project is the defect this section exists to prevent.
4. **A size gate.** The UI bridge is capped at 64 KiB per message (`docs/ENGINE_API.md`, bridge protocol v1) and the IPC frame has a hard limit (`kIpcFrameTooLarge`). A project with thousands of objects cannot cross either in one message. Therefore: project load, save and edit happen in the worker; the UI holds a summary and a handle, and asks for slices. `docs/QCORE_BULK_TRANSFER_DESIGN.md` is the existing design for the bulk path and this order does not replace it.

### 4.5 The time model

Keep the existing one, and make it the only one:

- Ticks are `int64` at `254016000000` per second, already in `model.hpp` and already documented as Premiere-compatible. One constant, one conversion pair, no second definition anywhere.
- A rate is `rational_rate{num, den}`, never a float. `[D06 §1]` shows a stack that handles NTSC rates, so a float fps is a defect waiting for the first 29.97 project.
- A keyframe position is ticks. A sequence duration is ticks. A timecode string is a formatting decision at the edge, never a stored value.
- Drop-frame timecode formatting and parsing belong in `qcore-media` as one function pair with its own tests, because the arithmetic is the part that is wrong in every implementation that writes it twice.
- *Inference:* the tick constant is already Premiere's, which is why `.prproj` and `.fcproj` round-trip without rounding. This is falsified if any reader converts through seconds as a float; the reader must be checked for that before the model change lands.

## 5. Decisions the dossier forces

Each row is a decision, the pick this order recommends, the evidence, and what would change the pick. A pick is a proposal to the owner, not an instruction to the implementer; section 6 says which stage each one blocks.

| # | Decision | Pick | Why, with evidence | What would change it |
| --- | --- | --- | --- | --- |
| 5.1 | Working colour space | Linear-light ACES AP1 (`ACEScg`) as the working space; `ACES2065-1` (AP0) for file interchange; one display transform at the edge | Adobe ships a full ACES 1.2 OCIO config and converts `ACEScct`/`ACEScc` to linear for processing `[D06 §6][D05 §5]`; a linear working space is the only one where the existing linear-light pipeline in `qcore-color` is correct by construction | If the eleven controls in `qcore-color` were authored against a display-referred space, moving them is a rewrite, not a refactor. Read `src/evaluator.cpp` before committing to this |
| 5.2 | ACES/OCIO boundary | OCIO is an **optional adapter** behind a `colour_transform` interface; the core owns linear float RGBA and ships a built-in sRGB/Rec.709 implementation so unit tests never need a config | The ACES config alone is 429.8 MB on disk `[D01 §2]`. A mandatory dependency that size cannot be in the test path of a colour module, and `ocioapiprovider.dll` is a separate provider module in Adobe too, at depth 3 in `[DJ]` | If a real project's LUTs must be evaluated identically to OCIO, the adapter must become required for those paths, not for the core |
| 5.3 | Time base | Keep `int64` ticks at `254016000000` per second, `rational_rate` for fps, no float seconds anywhere | Already in `model.hpp` and documented as Premiere-compatible; the dossier shows NTSC and drop-frame material that a float cannot carry `[D05 §1][D06 §1]` | Nothing found. A different constant would break the `.prproj`/`.fcproj` round trip that already passes |
| 5.4 | GPU path | `D3D11` + `HLSL` only, behind `qcore-gpu`, deferred until a dependency decision exists; no CUDA, no OpenCL, no Vulkan, no DirectML in v1 | Adobe runs five backends with 836 precompiled shaders and a 113 MB shader cache `[D05 §6][D06 §2]`. One team cannot maintain five backends, and the host is Windows-only, which makes D3D11 the cheapest correct path | A cross-platform host, or a measured CPU ceiling that D3D11 cannot clear. Both are later than v1 |
| 5.5 | Codec boundary | `FFmpeg` (LGPL build, dynamically linked, no GPL components) behind `qcore-codec` for containers and codecs; `WIC` for still images on Windows; no MainConcept-class licensed SDK in v1 | Adobe embeds FFmpeg as plain DLLs and treats MainConcept as a closed library behind `CodecSupport`/`MCSupport` `[D06 §1]`; a new format there is an importer plus a decoder library, which is exactly the plugin-plus-codec split in section 3 | A delivery format FFmpeg cannot encode at the required quality, or a licence review that rejects LGPL dynamic linking. Both are recorded in `docs/LICENCE-NOTES.md` before any code |
| 5.6 | Plugin isolation | In-process in v1, with the three mitigations in 3.6 | Adobe's in-process model is listed as a risk in its own dossier `[D07 §3]`, and a cross-process ABI before the ABI is stable would be redesigned twice | The first third-party plugin, or a plugin crash that loses document state |
| 5.7 | Automation surface | A JSON command surface over the existing IPC request/response, not a JavaScript object model; deferred past v1 | Adobe runs four parallel surfaces, and one of them, the QE DOM, is undocumented and version-fragile by its own description `[D04 §4]`. qcore already has a request/response protocol with error codes | A concrete automation request from a user that the JSON surface cannot express |

## 6. The staged build plan

Six stages, in this order, then what is deferred. Each stage is one branch, one pull request, one definition of done, and stops at the open pull request.

### Stage A: The layer map, written down

**Goal.** `docs/QCORE_LAYERS.md`: the table from section 2.1 with the evidence column kept, the dependency rule from 2.2 as a numbered rule, and one sentence per module saying which layer it is in and what it may include. Documentation only.

**Buildable now.** Yes. Nothing depends on it except the review of every later stage.

**Definition of done.** The document is on the branch. Every current module appears exactly once. Every new module in section 2.1 is marked as planned, not as existing. The local gate ran and the pull request body says a markdown-only push triggers no CI matrix.

**Stop.** The open pull request.

### Stage B: `qcore-media`: time and a frame, and nothing else

**Goal.** A new L3 module owning: the tick constant (moved, not copied, from `interchange/model.hpp`, with the old name kept as an alias until interchange migrates), `rational_rate`, `frames_to_ticks`/`ticks_to_frames`, a `timecode` format/parse pair including drop-frame, and `frame_desc` with the two v1 pixel formats. No codec, no GPU, no file I/O.

**Buildable now.** Yes. It has no dependency outside `qcore-base`.

**Definition of done.** Tests for: tick round trip at 24, 25, 29.97 and 59.94; drop-frame format and parse against hand-computed expectations with the arithmetic shown in the test; a rejected non-rational rate; `frame_desc` validation refusing a stride smaller than width times pixel size. Counts updated in `.github/scripts/expected_counts.json` in the same pull request, with the numbers as they came out.

**Stop.** The open pull request.

### Stage C: `qcore-project`: the property model

**Goal.** The typed property set, the keyframe track, the object table with both reference kinds, and the `class_id`. No file I/O. This is the subsystem that does not exist and that section 4 says everything else needs.

**Buildable now.** Yes, on top of Stage B for the tick type.

**Definition of done.** Tests for: every value kind round-tripping; a dangling reference returning a named error rather than a null; a keyframe inserted out of order landing in order; a duplicate `property_id` refused at insert; a blob value keeping its bytes and its hash; stable iteration order across two builds. No JSON in the module.

**Stop.** The open pull request.

### Stage D: `qcore-doc` commands over the model

**Goal.** `set_property`, `add_keyframe`, `remove_keyframe`, `move_clip` as `command` subclasses against Stage C types, with merge ids so a drag of a slider is one undo step and not two hundred.

**Buildable now.** Yes, on top of Stage C.

**Definition of done.** Tests for: undo restoring the exact prior value and keyframe set; a failing command leaving the document untouched (the stack contract in `command.hpp`); a macro of three property sets undoing as one; the merge behaviour asserted by depth, not by inspection.

**Stop.** The open pull request.

### Stage E: `.prproj` reads into the model

**Goal.** The reader in `qcore-interchange` produces Stage C objects instead of the flat `timeline_project` alone. Every unmodelled tag is recorded in `import_report::dropped` with tag and location. `preserved_prproj_xml` stays for the writer until the writer is modelled, and the pull request says so plainly.

**Buildable now.** Yes: the CC0 `.prproj` fixture is already on `main` and its tests pass.

**Definition of done.** The CC0 fixture parses into the model; the object count, class count and tag count **for that fixture** are printed by the test and asserted as that fixture's own numbers. The dossier's 1,065 objects / 40 classes / 534 tags `[D05 §1]` come from a different template and must not be used as expected values. Every blob keeps its hash. Two references of different kinds to the same object resolve to the same object, and that is asserted.

**Stop.** The open pull request.

### Stage F: `qcore-plugin`: the ABI, the registry, one built-in and one sample

**Goal.** The header from 3.4, the loader from 3.3, the refusal paths, one built-in importer adapter over `qcore-image`, one built-in effect adapter over a `qcore-color` control, and a sample plugin in the tree built from the public header only, proving the header is sufficient.

**Buildable now.** Yes, on top of Stage B for `frame_desc`.

**Definition of done.** Tests for each refusal: missing metadata export, `abi_major` 2, `struct_size` smaller than v1, duplicate id, id colliding with a built-in, a plugin that returns an error from `render`. The sample plugin is compiled in CI and its render output is compared against the built-in path for the same effect within a stated tolerance. Load order is deterministic across two runs.

**Stop.** The open pull request.

### Stage G: `qcore-codec`: one real importer behind the ABI

**Goal.** FFmpeg behind `qcore-codec` as a dynamically linked LGPL build, exposed as an importer through the Stage F ABI, plus a `docs/LICENCE-NOTES.md` entry naming the build, the components enabled, and what is excluded.

**Needs a new subsystem and an owner decision.** The dependency and its licence are the owner's call; the stage starts only after that decision is recorded, and the decision is one line: FFmpeg LGPL dynamic linking approved or not.

**Definition of done.** One video format decodes through the plugin path end to end; the licence note is in the same pull request; the build links dynamically and the note says how that was verified.

**Stop.** The open pull request.

### Deferred, with the trigger that would start each

| Deferred | Trigger |
| --- | --- |
| `qcore-gpu` and the effect GPU entry point | The D3D11 dependency decision, and a measured CPU ceiling on the Stage F effect path |
| Exporter class and `qcore-codec` encode | A delivery format the product must write, after Stage G |
| Audio pipeline and the audio-effect class | The first product requirement that has sound in it |
| Player and transmit hosts | A playback surface in the app |
| `qcore-ml` | A feature that cannot be done without inference, and a model whose licence permits redistribution |
| Automation surface | A concrete user automation request (5.7) |
| Out-of-process plugin isolation | The first third-party plugin (5.6) |

## 7. The legal and clean-room boundary

The dossier is a static survey: no disassembly, no decompilation, no key extraction, no license work, and the install it surveyed carries six binaries that no longer match Adobe's signature `[D07 §1-§2][D08 §1]`. That makes most of what it contains interop knowledge, and a small part of it off limits. The rule below is the one the implementers follow, and it is a rule about provenance, not about intent.

**The rule.**

1. **Facts about a file format may be used.** A tag name, a `ClassID` GUID, a container layout, a magic number, a field name, a version string observed by reading a file the owner has: these are interoperability facts. Use them, and record where each came from: the document and section, or the file and byte offset.
2. **Nothing from Adobe's source, headers or SDK may be copied.** No Adobe header, no struct definition from an SDK, no snippet, no comment, no constant that exists only in Adobe's code. If a value is not observable in a file we can read or in public documentation, it does not go into qcore.
3. **Nothing derived from a decompiled or disassembled function may be used.** The dossier contains none, and the first one that appears ends that line of work rather than changing the rule.
4. **Nothing from the six modified binaries may be trusted, and nothing about the modification may be studied.** `dvaappsupport.dll`, `dynamic-torqnative.dll`, `lec.dll`, `Registration.dll`, `RuntimeInstaller.dll` and `SweetPeaSupport.dll` do not match Adobe's signature `[D07 §2]`. Constants and import edges attributed to them are unverified, and the modification itself is out of scope for legal and ethical reasons, as the dossier itself states `[D07 §2]`.
5. **No Adobe binary, preset, LUT, model, shader or resource may be shipped or vendored.** Not one `.aex`, not one `.spi1d`, not one `.mogrt`, not one `.mlem`. A LUT that a user owns is loaded at runtime from the user's own path; it is never redistributed inside qcore.
6. **No parity claim, ever.** No test, comment or document may claim that qcore matches Premiere's output. Tests assert our numbers against our own fixtures with stated tolerances. This is the same rule as ORDER 64 section 2 item 8, and it exists for the same reason: a parity claim is unverifiable and it is also an invitation to reverse-engineer output rather than design it.
7. **A name is not a design.** Module names, class names and API shapes in this order are qcore's own. Where a name coincides with an Adobe name (`ImporterHost`, `Mechanism`, `Param`), the coincidence is because the concept is generic, not because the interface is copied.

**Provenance in code.** Every constant that came from observing a file carries a one-line comment naming the source file and what it is, in the form the repository already uses for limits. A constant with no such comment is a defect in review.

*Inference:* this rule set is stricter than the law requires in most jurisdictions. That is deliberate: the cost of proving a clean provenance trail later is much higher than the cost of writing one comment now.

## 8. Where the dossier is wrong, unsupported, or silent

Reported because the document is going into the repository as a reference and a reader will trust it.

**Contradictions and unsupported claims.**

1. **Centrality cannot exceed reachability, but the headline numbers do.** The index says `dvacore` is imported by 576 binaries `[D00 §1]`, while the architecture document says following the import graph from the executable reaches 236 modules `[D02 §1]`. At most 236 binaries can be reached that way. The likely explanation is that the centrality counts are over all 1,101 scanned files while the depth table is over the reachable subgraph, but the dossier never says so, and as written the two numbers cannot both describe the same graph. The layer table in this order uses the depth data and the centrality data as separate observations for that reason.
2. **One node in the layer graph is a modified binary.** `dvaappsupport.dll` has 144 importers and sits at depth 2 `[D02 §2]`, and it is one of the six files that no longer matches Adobe's signature `[D07 §2]`. Every edge attributed to it describes the modified file.
3. **"Every `.aex` embeds a copy of the AIF library"** is stated as a conclusion `[D03 §6]`. The evidence given is mangled C++ symbols and file size. That is consistent with the claim and does not prove it. It is an inference.
4. **"There is no hard boundary between the UI and the logic"** `[D02 §3]` is an inference from export counts and import edges. It is plausible and it is not proven, and the further step that the scripting object model is therefore tied to the UI is a second inference on top of it.
5. **The `.prproj` numbers describe one sample.** 1,065 objects, 40 classes and 534 tags come from one template `[D05 §1]`. Treating them as properties of the format is unsupported. The same applies to "there is no encryption; the only protection is complexity" `[D05 §1]`, which is a statement about one file.
6. **The shader directories are described as a precompiled cache rather than source** `[D05 §6]`. The absence of HLSL source is a fact about the install; "cache" is an inference from the presence of `.cso`/`.bo`/`.sig`.
7. **The byte-delta reasoning about the six modified files** (`13-17 bytes`, "a small patch that changes conditional instructions") `[D07 §2]` is speculation about a modification that is out of scope anyway. Do not build on it.
8. **The command-line switches** in `[D04 §8]` are explicitly hedged by the dossier itself: some strings may belong to the embedded CEF/Node runtime. Treat them as unverified.

**Silence, where this order had to leave a value open.**

- Keyframe storage beyond the first keyframe, and interpolation between keyframes. `[D05 §1]` shows `StartKeyframe*` only.
- The set of `ParameterControlType` values, and what each one means for a UI.
- How the two reference styles behave when they disagree, and whether a GUID reference can point at an object with no numeric id.
- Anything about performance. **There is not one throughput, latency or memory number in the nine documents.** Any statement that qcore is "comparable to Adobe" in speed has no evidence behind it from this dossier, and must be measured, not asserted.
- The `.epr` → exporter-parameter mapping beyond the tag names `[D05 §2]`.
- The meaning of the 4CC directory names under `MediaIO/systempresets` `[D03 §8]`.
- The ML models' input and output tensor shapes, which the dossier says live in `model_metadata.json` but does not reproduce `[D06 §3]`.
- Audio: no sample format, no channel layout, no mixer model anywhere in the dossier.

## 9. Done means

1. `docs/QCORE_LAYERS.md` states the six layers with qcore's names, the dependency rule, and one row per module.
2. `qcore-media` exists with the tick constant, rational rates, timecode with drop-frame, and a validated `frame_desc`, all tested.
3. `qcore-project` exists with the typed property set, keyframe tracks, the two-kind object table and a named dangling-reference error, all tested.
4. `qcore-doc` has commands over the model, and undo restores exact prior state under the existing stack contract.
5. `.prproj` reads into the model, unmodelled tags are reported, and the CC0 fixture's own counts are asserted as its own numbers.
6. `qcore-plugin` loads a plugin built from one public header, refuses the six wrong cases by name, and logs every load with a hash.
7. Every pick in section 5 is either implemented, or recorded in the pull request as waiting on the owner decision named there.
8. No file in the repository contains a copied Adobe header, constant without provenance, or parity claim.

## 10. What is not in this order

- Renaming any existing module. `qcore-color` stays `qcore-color`; the old `qcore-filmcraft` name is not revived.
- Any change to the eighteen CI checks, the gate scripts, the expected counts mechanism, or the suppression baseline.
- Any video editing feature, timeline UI, playback, audio or export. This order builds the ground those stand on.
- Any GPU, ML or automation work beyond the records and triggers in section 6.
- Any use of the six modified binaries, or of anything derived from a decompiled function.
- Any claim that a file qcore writes opens in another application.
