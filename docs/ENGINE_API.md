# QCore engine API

What an app developer needs from the twenty-six engine libraries. Written from the headers under `engine/<lib>/include` at version 0.3.0. When this page and a header disagree, the header wins; fix this page.

Windows is the shipping platform. Pure-logic parts (result, config, json, bridge protocol, IPC channel/router/framing, storage) also build and test on Linux. Win32-only classes are marked.

## 1. Libraries and public headers

All headers are included as `#include "qcore/..."`. Namespaces follow the header path.

| Library (CMake target) | Public headers | Namespace |
|---|---|---|
| `qcore-base` | `qcore/build_info.hpp`, `config.hpp`, `error.hpp`, `path_text.hpp`, `resource.hpp`, `result.hpp`, `verify.hpp`, `version.hpp`, `win32_handle.hpp` | `qcore` |
| `qcore-logging` | `qcore/logging.hpp`, `qcore/memory_monitor.hpp` | `qcore::logging`, `qcore` |
| `qcore-diagnostics` | `qcore/diagnostics.hpp` | `qcore::diagnostics` |
| `qcore-json` | `qcore/json/json.hpp` | `qcore::json` |
| `qcore-security` | `qcore/security/` `authenticode.hpp`, `credential_store.hpp`, `crypto.hpp`, `dpapi.hpp`, `errors.hpp`, `ipc_identity.hpp`, `process_hardening.hpp`, `revocation_state.hpp`, `secret_buffer.hpp`, `signature.hpp` | `qcore::security` |
| `qcore-storage` | `qcore/storage/` `atomic_file.hpp`, `cache.hpp`, `database.hpp`, `errors.hpp`, `instance_lock.hpp`, `recovery_journal.hpp`, `rollback_store.hpp`, `settings_store.hpp` | `qcore::storage` |
| `qcore-ipc` | `qcore/ipc/` `auth.hpp`, `channel.hpp`, `framing.hpp`, `process.hpp`, `protocol.hpp`, `router.hpp`, `transport.hpp` | `qcore::ipc` |
| `qcore-host` | `qcore/host/` `activation.hpp`, `bridge.hpp`, `diagnostics.hpp`, `host.hpp`, `lifecycle.hpp`, `recovery.hpp`, `security.hpp`, `storage_runtime.hpp`, `webview.hpp`, `window.hpp`, `worker_supervisor.hpp` | `qcore::host` |
| `qcore-codec` | `qcore/codec/` `stream.hpp`, `ffmpeg.hpp` (Windows build probe) | `qcore::codec` |
| `qcore-image` | `qcore/image/` `colour.hpp`, `decode.hpp`, `document.hpp`, `errors.hpp`, `format_errors.hpp`, `identify.hpp`, `jpeg.hpp`, `kra_xcf.hpp`, `ora_pdn.hpp`, `pdf.hpp`, `pixel.hpp`, `png.hpp`, `psd.hpp`, `svg.hpp`, `tiff.hpp` | `qcore::image` |
| `qcore-doc` | `qcore/doc/` `command.hpp`, `commands.hpp`, `document.hpp`, `errors.hpp`, `stack.hpp` | `qcore::doc` |
| `qcore-media` | `qcore/media/` `errors.hpp`, `frame.hpp`, `time.hpp` | `qcore::media` |
| `qcore-audio` | `qcore/audio/` `buffer.hpp`, `channel_layout.hpp`, `errors.hpp`, `meter.hpp`, `mixer.hpp`, `sample.hpp` | `qcore::audio` |
| `qcore-video` | `qcore/video/` `backend.hpp`, `driver.hpp`, `errors.hpp`, `frame.hpp`, `frame_cache.hpp`, `pool.hpp`, `request.hpp`, `scheduler.hpp` | `qcore::video` |
| `qcore-text` | `qcore/text/` `errors.hpp`, `glyph.hpp`, `line.hpp`, `shaped_run.hpp`, `style.hpp` | `qcore::text` |
| `qcore-gpu` | `qcore/gpu/` `gpu_device.hpp` | `qcore::gpu` |
| `qcore-project` | `qcore/project/` `class_id.hpp`, `errors.hpp`, `keyframe.hpp`, `object.hpp`, `property.hpp` | `qcore::project` |
| `qcore-color` | `qcore/color/` `colour_space.hpp`, `encode.hpp`, `errors.hpp`, `evaluator.hpp`, `preset.hpp` | `qcore::color` |
| `qcore-interchange` | `qcore/interchange/` `errors.hpp`, `formats.hpp`, `model.hpp`, `xml_dom.hpp` | `qcore::interchange` |
| `qcore-fonts` | `qcore/fonts/` `errors.hpp`, `index.hpp`, `source.hpp`, `store.hpp` | `qcore::fonts` |
| `qcore-plugin` | `qcore/plugin/` `api.h`, `builtins.hpp`, `errors.hpp`, `loader.hpp`, `registry.hpp`; `qcore/plugin/aex/` `errors.hpp`, `module.hpp` | `qcore::plugin` (C++ surface), C ABI in `api.h`, `qcore::plugin::aex` |
| `qcore-app` | `qcore/app/app_registry.hpp` | `qcore::app` |
| `qcore-render` | `qcore/render/render_graph.hpp` | `qcore::render` |
| `qcore-metadata` | `qcore/metadata/xmp_store.hpp` | `qcore::metadata` |
| `qcore-vector` | `qcore/vector/vector_path.hpp` | `qcore::vector` |
| `qcore-livelink` | `qcore/livelink/livelink_session.hpp` | `qcore::livelink` |

Dependency direction, read from the `#include` lines (`A` <- `B` means B includes A):

- `qcore-base` <- `qcore-logging` <- `qcore-diagnostics`; `qcore-base` <- `qcore-json`
- `qcore-base`/`qcore-logging` <- `qcore-security` <- `qcore-storage`; `qcore-base`/`qcore-logging`/`qcore-security` <- `qcore-ipc`
- `qcore-base`/`qcore-ipc`/`qcore-json`/`qcore-logging`/`qcore-security`/`qcore-storage` <- `qcore-host`
- `qcore-base` <- `qcore-media` <- `qcore-project` <- `qcore-doc`
- `qcore-base` <- `qcore-audio`
- `qcore-base`/`qcore-media` <- `qcore-video`
- `qcore-base` <- `qcore-codec` (FFmpeg is private and Windows-only)
- `qcore-base`/`qcore-json` <- `qcore-app`
- `qcore-base` <- `qcore-render`
- `qcore-base` <- `qcore-gpu`
- `qcore-base`/`qcore-json` <- `qcore-metadata`
- `qcore-base` <- `qcore-vector`
- `qcore-base` <- `qcore-livelink`
- `qcore-base`/`qcore-image` <- `qcore-text`
- `qcore-base` <- `qcore-image`; `qcore-base`/`qcore-image`/`qcore-json` <- `qcore-color`
- `qcore-base`/`qcore-json`/`qcore-media` <- `qcore-interchange`
- `qcore-base`/`qcore-color`/`qcore-image`/`qcore-logging`/`qcore-media`/`qcore-security` <- `qcore-plugin`

### Codec stream metadata

`qcore::codec::media_descriptor` holds the container name, optional duration in
project ticks, and streams. Each stream has a unique index, codec name, positive
rational time base, and optional duration in that stream's time-base units.
Those units are not project ticks. `validate()` rejects invalid descriptors and
checks that the variant matches the stream kind: video and audio carry their own
metadata, while subtitle and data streams carry neither. Format and channel-layout
names pass through unchanged. This is a portable metadata boundary, not a file
probe or decoder. The Windows FFmpeg build probe stays separate.

### What is internal

- Anything under `engine/<lib>/src/`, including `engine/qcore-host/src/detail/*.hpp` and `engine/qcore-ipc/src/detail/*.hpp`. These are not on the include path of consumers. Do not include them.
- Anything in a `detail` namespace inside a public header (for example `qcore::storage::detail::io_backend`, `qcore::diagnostics::detail::prune_old_dumps`, `qcore::security::detail::*`, `qcore::ipc::detail::next_free_id_from`, `qcore::doc::detail::set_allocation_failure_for_test`). They are visible for testing, not supported.
- Anything in an `#ifdef QASSIMZ_TESTING` block and every member named `*_for_test` (for example `host::storage_for_test()`, `host::worker_for_test()`, `deterministic_token_source`). Production builds do not define `QASSIMZ_TESTING`.
- Private members of any class. Several classes are pimpls (`job_object`, `child_process`, `named_pipe_transport`, `statement`).

## 2. Result and error model

No exceptions cross a public API. Failure is a value.

```cpp
template <typename T, typename E = qcore::error> class qcore::result;   // result<void> exists too
struct qcore::error { int code; std::string message; std::string category; };
```

- Build: `result<T>::ok(v)`, `result<T>::err(error)`, `result<void>::ok()`. Make an error with `qcore::make_error(code, message, category)`.
- Inspect: `has_value()`, `value()`, `error()`, `value_or(fallback)`. `std::move(r).take_value()` moves the value out (needed for `result<std::unique_ptr<T>>`).
- Chain: `and_then`, `transform`, `or_else`. Callables get a const reference.
- **Misuse aborts.** `value()` on an error result, or `error()` on a value result, calls `QCORE_VERIFY` and aborts in every build type. Always check `has_value()` first. `QCORE_VERIFY` is for programmer errors, never for validating input.
- `error::to_string()` gives `"[category:code] message"`.
- **A cleanup path catches everything.** A destructor, or any path whose job is to put something back, catches `...` and swallows: it has nowhere to report to, and its only alternative is terminating the process. Mark it `noexcept`. An `error_code` overload suppresses filesystem errors, not an allocation failure, so the catch is what makes the guarantee real rather than the signature. A constructor is the opposite case and keeps throwing: one that cannot do its job should fail where someone can see it.

### A refusal is a no-op

Every operation that can refuse leaves its object exactly as it was, and every check that can refuse runs before anything is mutated. This is a rule, not a preference: a caller that gets an error is entitled to fix its arguments and try again, and a partial mutation behind an error is the one failure a caller can neither see nor undo.

Two instances in `qcore-video`, both found by a test rather than by review, and both the same shape:

- `frame_cache::insert` on the replacement path removed the old entry and corrected the byte total before the eviction loop ran, so a cache could end up holding more than its budget (REG-192).
- `frame_pool::acquire` ran the "drop a free buffer to make room" loop before checking whether the buffer could fit at all, so asking a 32-byte pool for a 64-byte buffer emptied the free list and then refused (buffer-pool stage).

A reviewer holds a new module to it with one question: for every path that returns an error, what has changed by then? If the answer is anything at all, the check belongs earlier.

### Error codes

Codes are plain ints. Match on `category` and `code` together. The blocks in the table below are a partition: no two modules share a number, and `.github/scripts/check_error_code_blocks.py`, a CI step on the Windows and Linux jobs, fails when two modules claim one block or a code falls outside its module's block. The host's WebView2 and activation codes used to sit at 1001-1010, inside the IPC block (REG-157); they now live in the host block 9001-9099.

| Range | Where | Header | Category seen in this codebase |
|---|---|---|---|
| 0-5 | common codes `kOk`, `kNotFound`, `kInvalidArgument`, `kIoError`, `kUnsupported`, `kInternal` | `qcore/error.hpp` (`qcore::errors`) | per library (for example `config`, `logging`, `host.lifecycle`) |
| 1001-1018 | IPC | `qcore/ipc/protocol.hpp` (`qcore::ipc::errors`) | `qcore.ipc` |
| 2001-2020 | security | `qcore/security/errors.hpp` (`qcore::security::errors`) | `qcore.security` |
| 3000-3013 | storage | `qcore/storage/errors.hpp` (`qcore::storage::errors`) | `qcore.storage`; storage bring-up in the host uses `qcore.host.storage` |
| 4000-4099 | image | `qcore/image/errors.hpp` (`qcore::image::errors`) | `qcore.image` |
| 5001-5010 | interchange | `qcore/interchange/errors.hpp` (`qcore::interchange::errors`) | `qcore.interchange` |
| 6001-6008 | image document and format codecs | `qcore/image/format_errors.hpp` (`qcore::image::errors`) | `qcore.image` |
| 7001-7010 | colour | `qcore/color/errors.hpp` (`qcore::color::errors`) | `qcore.color` |
| 8000-8099 | doc | `qcore/doc/errors.hpp` (`qcore::doc::errors`) | `qcore.doc` |
| 9001-9099 | host (9001-9010 assigned) | `qcore/host/webview.hpp`, `qcore/host/activation.hpp` | `host.webview` for the two WebView2 codes |
| 10001-10099 | plugin (10001-10021 assigned) | `qcore/plugin/errors.hpp` (10001-10014), `qcore/plugin/aex/errors.hpp` (10015-10021) | `qcore.plugin` |
| 11001-11099 | fonts (11001-11014 assigned) | `qcore/fonts/errors.hpp` (`qcore::fonts::errors`) | `qcore.fonts` |
| 12001-12099 | audio (12001-12012 assigned) | `qcore/audio/errors.hpp` (`qcore::audio::errors`) | `qcore.audio` |
| 14001-14099 | video (14001-14018 assigned) | `qcore/video/errors.hpp` (`qcore::video::errors`) | `qcore.video` |
| 13001-13099 | text (13001-13008 assigned) | `qcore/text/errors.hpp` (`qcore::text::errors`) | `qcore.text` |
| 15001-15099 | gpu (15001-15005 assigned) | `qcore/gpu/gpu_device.hpp` (`qcore::gpu::errors`) | `qcore.gpu` |

IPC (1001-1018): `kIpcBadMagic`, `kIpcUnsupportedVersion`, `kIpcFrameTooLarge`, `kIpcBadEnvelope`, `kIpcHandshakeRequired`, `kIpcUnknownType`, `kIpcBadPayload`, `kIpcHandlerFailed`, `kIpcUnauthorized`, `kIpcTimeout`, `kIpcNotConnected`, `kIpcInvalidToken`, `kIpcPeerMismatch`, `kIpcReconnectExhausted`, `kIpcCancelled`, `kIpcTooManyPending`, `kIpcOutboundFull`, `kIpcTransportError`.

Security (2001-2020): `kSecurityDllHardeningFailed` 2001, `kSecurityDaclFailed` 2002, `kSecurityReparsePointRejected` 2003, `kSecurityPathOutsideRoot` 2004, `kSecurityAccessDenied` 2005, `kSecurityPeerPidMismatch` 2006, `kSecurityPeerTokenUnreadable` 2007, `kSecurityPeerSidMismatch` 2008, `kSecurityNotConfigured` 2009, `kSecurityCryptoFailed` 2010, `kSecurityDpapiFailed` 2011, `kSecurityEnvelopeInvalid` 2012, `kSecurityCredentialFailed` 2013, `kSecuritySignatureInvalid` 2014, `kSecurityRollbackRejected` 2015, `kSecurityAuthenticodeInvalid` 2016, `kSecurityThumbprintMismatch` 2017, `kSecurityRevocationStale` 2018, `kSecurityKeyRevoked` 2019, `kSecurityWorkerIntegrityMismatch` 2020.

Storage (3000-3013): `kStorageIoFailed`, `kStorageDiskFull`, `kStorageSharingViolation`, `kStorageAlreadyRunning`, `kStorageJournalCorrupt`, `kStorageSettingsInvalid`, `kStorageSchemaTooNew`, `kStorageNotFound`, `kStorageCorrupt`, `kStorageAccessDenied`, `kStorageDatabaseError`, `kStorageMigrationFailed`, `kStorageBackupFailed`, `kStorageCorruptionDetected` (3000 up to 3013 in that order).

Image (4000-4020 assigned of 4000-4099): `kImageInvalidDimensions` 4000, `kImageBufferSizeMismatch` 4001, `kImageProfileTruncated` 4002, `kImageProfileBadSignature` 4003, `kImageProfileSizeMismatch` 4004, `kImageProfileTagOutOfBounds` 4005, `kImageProfileUnsupportedVersion` 4006, `kImageProfileMissingTag` 4007, `kImageProfileTooLarge` 4008, `kImageProfileUnsupported` 4009, `kImageProfileInvalidTagData` 4010, `kImageAllocationFailed` 4011, `kImageUnsupportedFormat` 4012, `kImageTruncatedFile` 4013, `kImageDimensionTooLarge` 4014, `kImageDecodedTooLarge` 4015, `kImageSizeOverflow` 4016, `kImageDecodeTimeout` 4017, `kImageMultiFrameUnsupported` 4018, `kImageFileTooLarge` 4019, `kImageDecodeFailed` 4020. Each malformed ICC profile class carries its own code (ORDER 55 rule 37c), so a truncated file reads differently from a lying one in a support log. The 4012-4020 codes are the ones `decode()` returns; the format codecs themselves report the 6001-6008 codes above, and the decode layer maps them (6004 becomes 4015, 6007 becomes 4012, 6008 becomes 4013, 6002 becomes 4013 when the structural pre-check or the codec message identifies truncation, everything else 4020) while keeping the original code and message in the returned text.

Doc (8000-8008 assigned of 8000-8099): `kDocNothingToUndo` 8000, `kDocNothingToRedo` 8001, `kDocNestedMacro` 8002, `kDocMacroNotOpen` 8003, `kDocJobInFlight` 8004 (reserved for the Part 5 jobs integration, rule 69; not returned by the PR 5 stack), `kDocNullCommand` 8005, `kDocNullListener` 8006, `kDocUnknownListener` 8007, `kDocMacroOpen` 8008. When a command's `redo()` or `undo()` fails, the stack propagates the command's own error unchanged; there is no doc wrapper code.

Host (9001-9010 assigned of 9001-9099): `kErrorWebView2RuntimeMissing` 9001 and `kErrorWebView2RuntimeTooOld` 9002 in `qcore/host/webview.hpp`; `kActivationBadRecord` 9003, `kActivationRecordTooLarge` 9004, `kActivationTooOld` 9005, `kActivationBadNonce` 9006, `kActivationBadPath` 9007, `kActivationBadOrigin` 9008, `kActivationUnsupportedVersion` 9009, `kActivationDeliveryTimeout` 9010 in `qcore/host/activation.hpp`. Before REG-157 these were 1001-1010.

Plugin (10001-10021 of 10001-10099): `kMissingMetadata` 10001 through the fourteen codes in `qcore/plugin/errors.hpp` (REG-166), then the After Effects adapter's seven in `qcore/plugin/aex/errors.hpp`: `kPluginFileUnreadable` 10015, `kPluginNotPeImage` 10016, `kPluginImageTruncated` 10017, `kPluginImageUnsupported` 10018, `kPluginExportTableUnreadable` 10019, `kPluginResourceTableUnreadable` 10020, `kPluginPiplMalformed` 10021 (REG-169).

Fonts (11001-11014 of 11001-11099): `kFontsIndexStale` 11001, `kFontsIndexUnreachable` 11002, `kFontsSchemaUnsupported` 11003, `kFontsIndexInvalid` 11004, `kFontsFileMissing` 11005, `kFontsHashMismatch` 11006, `kFontsFaceMismatch` 11007, `kFontsCacheCorrupt` 11008, `kFontsLicenceMissing` 11009 in `qcore/fonts/errors.hpp` (ORDER 66 section 2.4), then the module's own five: `kFontsIndexUnreadable` 11010, `kFontsSourceRejected` 11011, `kFontsSourceFailed` 11012, `kFontsDuplicateId` 11013, `kFontsCursorInvalid` 11014. The first nine are the states the library screen shows; the last five explain why an operation could not start.

Audio (12001-12012 of 12001-12099): `kAudioInvalidSampleRate` 12001, `kAudioInvalidChannelLayout` 12002, `kAudioUnsupportedSampleFormat` 12003, `kAudioBufferShapeMismatch` 12004, `kAudioBufferMisaligned` 12005, `kAudioLayoutMismatch` 12006, `kAudioFrameCountMismatch` 12007, `kAudioSampleRateMismatch` 12008, `kAudioGainOutOfRange` 12009, `kAudioNonFiniteSample` 12010, `kAudioSampleIndexOutOfRange` 12011, `kAudioBlockOverflow` 12012 in `qcore/audio/errors.hpp` (audio Stage A, REG-190). A null `mix_input::buffer` is the common `kInvalidArgument` carried in the `qcore.audio` category, because a caller with no buffer has made a caller mistake rather than reached a module state.

Video (14001-14018 of 14001-14099): `kVideoInvalidRate` 14001, `kVideoInvalidFrameNumber` 14002, `kVideoFrameShapeRefused` 14003, `kVideoFrameTooLarge` 14004, `kVideoFrameTooLargeForCache` 14005, `kVideoDuplicateRequest` 14006, `kVideoUnknownRequest` 14007, `kVideoResponseMismatch` 14008, `kVideoTimestampMismatch` 14009, `kVideoPendingLimitReached` 14010, `kVideoSequenceMismatch` 14011, `kVideoInvalidSchedulerOptions` 14012 (video Stage A, REG-192), `kVideoBackendRefused` 14013, `kVideoBackendEndedEarly` 14014, `kVideoBackendStalled` 14015, `kVideoBackendFailed` 14016, `kVideoAllocationFailed` 14018 (video Stage B, REG-193) in `qcore/video/errors.hpp`. A null image handed to `make_response` is the common `kInvalidArgument`, and a request id of 0 is the same code, carried in the `qcore.video` category. The frame descriptor is not re-validated by this module: a descriptor `qcore::media::validate` refuses is reported as 14003 with the media message kept in the text.
Text (13001-13008 of 13001-13099): `kTextInvalidStyle` 13001, `kTextInvalidUtf8` 13002, `kTextUnsupportedScript` 13003, `kTextUnsupportedFeature` 13004, `kTextShapingUnavailable` 13005, `kTextShapingFailed` 13006, `kTextMetricOverflow` 13007, `kTextInternal` 13008 in `qcore/text/errors.hpp` (ORDER 68 Stage A, REG-194). The block starts at 13001 because 11001-11099 is fonts and 12001-12099 is audio; the gate manifest carries its own `"text"` row, so the partition holds for it the same way it holds for every other module. A negative line metric is the common `kInvalidArgument` carried in the `qcore.text` category, because a caller with a negative ascent has made a caller mistake rather than reached a module state. Codes 13003, 13004 and 13006 are reserved for the shaping stage and no Stage A path returns them.
Two specifics worth knowing: a DPAPI envelope written by another Windows user fails with `kSecurityAccessDenied` (2005), while a corrupt or tampered envelope is `kSecurityDpapiFailed` (2011). The host exit codes are named constants in `host.hpp`: `kExitClean` 0, `kExitStartupFailure` 1, `kExitTeardownFailure` 2, `kExitRuntimeMissing` 3, `kExitBrowserFailure` 4; use `exit_code_for_startup_error(error)` to map a `host::create` failure.

A WebView2 startup failure does not end the process. When the startup chain fails or its deadline trips, the host records the verdict, moves to `lifecycle_state::degraded`, keeps its message loop running and paints a native start screen in its own window (a plain sentence; the hop report stays in `host::startup_status_snapshot()` and in the support bundle). `startup_status_snapshot()` returns `{state, progress, failure_message}` and is readable from any thread. A missing or too-old WebView2 Runtime no longer exits `kExitRuntimeMissing` either: it degrades, and the start screen says the Runtime is missing because that is the one startup failure a person can act on. `kExitStartupFailure` and `kExitRuntimeMissing` now cover only failures of `host::create()` itself - a failure that leaves no window to show a message in. The startup deadline is a single constant, `kDefaultStartupDeadline` (120 s) in `webview.hpp`, defaulted into both `host_options` and `webview_options`: it exists to catch a hang, not to bound a cold start, and measured cold controller creation on the CI runners spans 4 s to 26.4 s.

## 3. Threading rules

| Component | Rule |
|---|---|
| `result`, `error`, `config`, `json::value`, `secret_buffer` | Plain values. No internal locking. Share only if you only read. |
| `logging::logger` | Thread-safe. `log()` is callable from any thread and does not block on disk. The async file queue holds 1024 records; when full, records are dropped and `dropped_count()` rises. Redaction runs before any sink. `set_instance_options()` must run before the first `instance()` call, single-threaded. `flush()` waits up to 5 s and returns `kInternal` on timeout. |
| `diagnostics` crash handler | Install once at startup. The exception filter allocates nothing in project code. `install_crash_handler` fails with `kInvalidArgument` if a composed dump path exceeds the 1024-wchar buffer. Non-Windows returns `kUnsupported`. |
| `security::in_memory_rollback_guard` | Thread-safe (internal mutex). |
| `storage::persistent_rollback_guard` | Thread-safe in process, and safe across processes sharing the same path (advisory lock file `<path>.lock`). |
| `storage::database`, `statement`, `transaction` | Confined to one thread. Not safe for concurrent use. |
| other `storage` types (`settings_store`, `cache`, `recovery_journal`, `instance_lock`) | No internal locking documented in the headers. Treat as single-thread owned. |
| `storage_runtime` | One thread only (the host's UI thread). |
| `ipc::channel`, `ipc::router`, `ipc::named_pipe_transport` | **Not thread-safe.** One pump thread owns every call into all three, and their destruction. Router registration and subscription happen on the pump thread between pump rounds. Handlers run inline on the pump thread. Destroy the transport before the channel. Full contract: `docs/IPC_THREADING_CONTRACT.md`. |
| `host::worker_supervisor` | `start()`, `stop()`, `status()`, `wait_first_outcome()` are safe from any thread. `call()` queues the request; its callback runs on the supervisor's pump thread (or on the caller's thread with `kIpcNotConnected` when no pump thread exists). `start()`/`stop()` from a `call()` callback return `kInvalidArgument`. |
| `host::host` | Create and `run()` on the same thread; it becomes the UI thread (STA). `run()` on another thread fails with `kExitStartupFailure`. `request_shutdown()` and `worker_status()` are safe from any thread. `register_handler()`, `emit_event()`, `window_handle()` are UI thread only. `lifecycle::state()` is an atomic read from any thread. |
| `host::bridge`, `recovery`, `window`, `webview` | UI thread only. |
| `audio::audio_buffer`, `mixer`, `meter` | Plain values over memory the caller owns. Nothing here locks or allocates, so two mixes into the same destination from two threads race on the caller's samples; one bus belongs to one thread. |
| `video::frame`, `frame_cache`, `decode_scheduler` | No internal locking and no threads: the scheduler does not decode, time or pump anything, so one scheduler belongs to one thread and the caller owns the loop between `next_request()` and `deliver()`. A `frame` is shared through `std::shared_ptr` and is treated as immutable once it is in a cache; writing through `mutable_bytes()` of a shared frame changes what every holder sees. |
| `text::style`, `glyph`, `shaped_run`, `line` | Plain values. No internal locking and no shared state; `shape()` reads only its arguments. Share only if you only read. |

## 4. Library reference

### qcore-base

- `result`, `error`: section 2.
- `config`: `key = value` text. `load_file(path)`, `from_string(text)`, `get_string/get_int/get_bool/get_double(key)` (strict parsing; bool accepts only `true false 1 0`), `set(...)` overloads, `load_environment(prefix)`, `contains`, `keys`. Missing key is `kNotFound`, bad value `kInvalidArgument`, unreadable file `kIoError`. Keys are lowercase letters, digits, `_` and `.`.
- `scope_exit` / `scope_guard`, `unique_resource<R, Deleter>`: move-only RAII. Callables and deleters must be `noexcept`. Test emptiness with `operator bool`, not by comparing `get()`.
- `unique_handle` (`win32_handle.hpp`, Windows only): RAII `HANDLE`; both `nullptr` and `INVALID_HANDLE_VALUE` read as empty.
- `QCORE_VERIFY(cond)` (`verify.hpp`): always-on abort.
- `path_to_utf8(path)`, `path_from_utf8(text)` (`path_text.hpp`): use these instead of `path::string()`, which throws on Windows for non-ANSI folder names.
- `version_major/minor/patch()`, `version_string()`, `engine_name()`; `compiler_name()`, `compiler_version()`, `cxx_standard()`, `build_type()`, `git_commit()`.

### qcore-logging

- `logging::logger` (non-copyable, non-movable). Construct with `logger_options` (`min_level`, `file_path`, `max_file_bytes` 1 MiB, `max_rotated_files` 3, `ring_capacity` 256, `console_sink`, `debugger_sink`). Log with `log(level, message, source, fields)` or `trace/debug/info/warning/error/fatal`. `add_secret(literal)` scrubs a value from all output; keys that look sensitive are redacted too. `recent_breadcrumbs(n)`, `copy_recent_breadcrumbs(span<breadcrumb_snapshot>)` (the no-allocation crash-path form), `file_error()`, `dropped_count()`, `flush()`. `logger::instance()` is the process-wide logger the crash handler reads.
- `memory_snapshot`, `current_process_memory()`: working set, private bytes, peak. On Linux private bytes is VmRSS.

### qcore-diagnostics

- `install_crash_handler(crash_handler_options{dump_directory, dump_prefix, max_dump_files})`, `uninstall_crash_handler()`. Writes a minidump plus a JSON `crash_report` beside it; prunes old pairs at install (default keep 10).
- `capture_stack_trace(max_frames)`, `write_crash_report(path, report)` (works on every platform).
- `crash_backend` is the extension interface; `wer_crash_backend` is the only implementation.
- `diagnostics::test::deliberate_null_crash()` is for the crash-test binary only.

### qcore-json

- `json::value`: null, boolean, number, string, object. Factories `boolean`, `number`, `integer`, `unsigned_integer`, `string`, `object`; accessors `as_boolean/as_number/as_string/as_object` abort on the wrong kind, so check `kind_of()` or `is_*()` first. `integer()` and `unsigned_integer()` keep the exact 64-bit value they were given: `is_integer()` says one is stored, and `as_integer()`/`as_unsigned_integer()` return it exactly or fail with `kInvalidArgument` (wrong kind, fractional, or out of range). `as_number()` is the double view and is exact only to 2^53; `to_string()` prints the exact integer digits, so a value above 2^53 survives a write. `find(key)` returns a pointer or null. `to_string()` is compact JSON.
- `json::parse(text)`: strict. Rejects duplicate keys, trailing data and depth over `kMaxJsonDepth` (32), and rejects arrays unless the caller passes `parse_options{.allow_arrays = true}` (see Opt-In Array Support below). Failure messages start with `bad_json: `. An integer literal with no fraction and no exponent that fits `int64`/`uint64` becomes an exact integer value, so `9007199254740993` round-trips unchanged; every other number is a double.

### qcore-security

- Process hardening (`process_hardening.hpp`): `harden_dll_loading(scope)` (call first in `main`; `system32_only` or `system32_and_application_dir`), `secure_data_directory(dir)` (creates the directory with a current-user-only DACL), `open_file_no_reparse(path, options)` returning `unique_file_handle`, `final_path_of_handle`, `is_path_within(query)`, `is_handle_within_root(root, handle)`.
- `secret_buffer`: heap-backed, move-only, zeroed on destruction. `secret_buffer::from_bytes(span)`, `bytes()`, `size()`, `reset()`. `secure_zero(ptr, size)`.
- `sha256(span)`, `constant_time_equal(a, b)`, `sha256_digest` (32-byte array) (`crypto.hpp`).
- DPAPI (`dpapi.hpp`): `dpapi_protect(plaintext, entropy_id)` returns an envelope (8-byte `QSEC` header plus ciphertext); `dpapi_unprotect(envelope)` returns a `secret_buffer`; `parse_dpapi_envelope`.
- Credential Manager (`credential_store.hpp`): `credential_store(purpose, secret)`, `credential_load(purpose)`, `credential_erase(purpose)`. Target names are `QASSIMZ/<purpose>`. Secrets are limited to `kMaxCredentialSecretBytes` (512).
- Signatures (`signature.hpp`): Ed25519 with domain separation and rollback protection. `verify_pinned_payload(request, guard)`, `verify_and_commit_pinned_payload(request, guard, apply_fn)` (records the version before `apply_fn` runs), `verify_revocation_payload`. `rollback_guard` is the interface; `in_memory_rollback_guard` is for tests and tools, `storage::persistent_rollback_guard` is the durable one. Production public keys are pinned in `src/signature.cpp`.
- Revocation (`revocation_state.hpp` for the data, `authenticode.hpp` for the stores): `revocation_record`, `revocation_state`, `encode_revocation_record` / `parse_revocation_record`, `encode_revocation_state` / `parse_revocation_state`, `ingest_revocation_payload`, `verify_pinned_payload_with_revocation`, `verify_and_commit_pinned_payload_with_revocation`. A revoked-key set is persisted through `revocation_state_store` (`in_memory_revocation_state_store`, `dpapi_file_revocation_state_store`), which sits beside `revocation_timestamp_store`; the 30-day offline cap is enforced in one place, `evaluate_revocation_policy`.
- Authenticode (`authenticode.hpp`): `verify_authenticode_file(path, options)` and `verify_authenticode_handle`, publisher pinned by SHA-256 thumbprint, with a 30-day offline revocation cap via `revocation_timestamp_store`. `extract_signer_sha256_thumbprint(path)`.
- IPC peer identity (`ipc_identity.hpp`): `inspect_pipe_client(handle)`, `decide_pipe_client(identity, expected_pid)`.

### qcore-storage

Windows data lives under one secured root. Open order for a whole stack is in `storage_runtime` (below); use these classes directly only for embedders.

- `write_file_atomic(path, bytes, atomic_write_options)`: temp file in the same directory, flush, atomic replace. Retries sharing violations (default 10 attempts, 25 ms doubling to 200 ms) and access-denied (default 3). `cleanup_orphan_temps(dir)` at startup.
- `instance_lock::acquire(lock_file)`: single-instance guard held for the process lifetime. A second holder gets `kStorageAlreadyRunning`.
- `recovery_journal::open(path)`, `begin(op, detail)`, `complete(op)`, `pending()`, `compact()`, `torn_tail()`. Corrupt journals are quarantined and `open` fails with `kStorageJournalCorrupt`; the next `open` recovers.
- `settings_store::load(path, supported_schema)`: versioned JSON, writes keep a `.bak`, load falls back to it (`recovered_from_backup()`); both corrupt gives `kStorageSettingsInvalid`; newer schema gives `kStorageSchemaTooNew`. `find_string/find_bool/find_number`, `set_string/set_bool/set_number/set_integer`, `set_secret/get_secret` (DPAPI-wrapped), `save()`. The key `schema_version` is reserved.
- `database::open(path, max_supported_schema_version)`: SQLite in WAL mode with synchronous=FULL, foreign keys on, busy timeout 5 s, all verified at open; `quick_check` runs on every open. One SQL statement per `prepare`/`exec`, values always bound. `migrate(std::vector<migration>)` runs one transaction per step with a verified backup first. A newer on-disk schema fails with `kStorageSchemaTooNew` and the file is untouched. `transaction` rolls back on destruction unless committed.
- `cache::open(dir, cache_options)`: quota-bounded (default 256 MiB), SHA-256 checked entries, LRU by day. `put/get/erase/clear`. A corrupt entry is erased and reported as `kStorageCorrupt`.
- `persistent_rollback_guard::open(path)` returns `std::unique_ptr`. Also holds `last_revocation_check()` / `record_revocation_check()`.

### qcore-ipc

Layering: `protocol` (envelope, limits, codes) and `framing` (length-prefixed frames, strict incremental decoder) are pure. `channel` is the connection state machine (handshake, pending requests with timeouts, heartbeats, reconnect backoff, per-second inbound frame cap). `router` dispatches requests to handlers and fans out events. `named_pipe_transport` moves bytes over a Windows Named Pipe. `job_object` and `child_process` launch and contain a worker.

- Envelope: magic `QIPC`, version 1 (`kIpcProtocolVersion`, independent of the app version), kinds handshake/request/response/event/heartbeat, 1 to 128 byte UTF-8 type, opaque payload. Defaults: frame 1 MiB (hard max 16 MiB), 64 pending requests (hard max 1024), 4 MiB outbound (hard max 16 MiB). Validate with `validate_ipc_options`.
- `channel::create(options, clock, tokens, authorizer, router*, on_response, logger*)`. Time comes from an injected `clock_source`; `tick()` drives timeouts. Send with `send_request(type, payload)` (returns the correlation id; the answer arrives in `on_response`) and `send_event`. Move bytes with `take_outbound()` and `on_bytes_received()`. A protocol violation closes the channel; a late response with an unknown id is dropped and the channel stays up.
- `router::register_handler(type, fn[, validator])`. The validator runs first; false gives `bad_payload` and the handler never runs. Unknown types answer `unknown_type`. Error responses carry the code string with the error flag set.
- `default_authorizer(worker_allowlist, worker_event_allowlist)`: the worker role is allowed only what is listed. Empty lists mean the worker may do nothing.
- `named_pipe_transport::create(pipe_transport_options, channel*, logger*)`, `connect()`, `pump()` (call in a loop; it also drives `channel::tick()`), `disconnect()`, `close()`. `cng_token_source` produces the 32-byte session token.
- `job_object::create(job_object_options)`: kill-on-close, no breakaway, optional active-process limit. `child_process::launch(options, job*)`, `wait_for_exit`, `terminate`.

### qcore-host

Windows only (Win32 + WebView2).

- `host::create(host_options)` returns `result<std::unique_ptr<host>>`. The host never moves after creation. `run()` returns an exit code. Key `host_options` fields: `app_id` (required, non-empty, usable as a folder name), `window`, `webview` (user data folder, allowed host, `ui_folder`), `storage_root` (empty means storage disabled), `enable_worker`, `worker_exe_path`, `on_worker_failed`, `on_degraded`, `worker_signer_thumbprint`, `require_signed_worker` (secure default true), `teardown_watchdog_deadline` (30 s), `memory_warning_bytes`, `max_renderer_failures`, `renderer_failure_window_seconds`.
- After create: `register_handler(type, fn[, validator])` for custom bridge messages, `emit_event(type, json_object)` to push to the UI, `storage_status()`, `worker_status()`, `database()`, `window_handle()`, `current_state()`, `request_shutdown()`.
- `database()` returns the host's one connection to `qassimz.db` (nullptr when storage is disabled or create() has not finished). UI thread only, like the storage runtime it belongs to — and that is the thread bridge handlers run on, so an app handler may use it directly for its own tables. The host lends the connection rather than the app opening a second one: a second connection would be a second writer to state the instance lock and the migration path already govern.
- The host exposes no public accessor to its `storage_runtime` or `worker_supervisor` (only the `*_for_test` ones). An app that needs direct worker calls today composes that class itself, as in section 5, or registers a bridge handler inside the host process; direct storage access is `database()` above.
- Bridge protocol v1 (`bridge.hpp`): JSON envelope `{v, id, type, payload}`, max 64 KiB, origin must be `https://<allowed_host>` (default `app.qassimz.local`), payload must be an object, exact-match type allowlist, errors to the page carry one fixed generic message per code. Built-in types: `host.ping`, `host.get_version`, `host.get_memory`, plus `host.reload_ui`, `host.set_fullscreen`, `host.debug_crash_renderer` (`host.cpp:1797`, denied in NDEBUG builds) and `host.shutdown` (`host.cpp:1719`). The shipped app adds `host.get_crash_notice`, `host.open_crash_folder`, `host.ack_crash_notice`, `host.open_document` (`apps/qassimz-host/src/main.cpp:578`), `host.get_pending_document` (`:543`), `host.ack_document_open` (`:560`), and `app.get_state` - the Home screen's single snapshot (`contract_version`, `lifecycle`, `storage{enabled,degraded,notes}`, `worker{enabled,state,restart_count,degraded,failure_reason,last_error,dropped_log_lines}`, `project_open`), built by `apps/qassimz-host/src/app_state.cpp` from `current_state()`, `storage_status()` and `worker_status()`; `notes` is one `\n`-separated string because protocol v1 carries no arrays, and `project_open` is false until a project session exists. The home screen's `home.list_recent` and `home.remove_recent` are the shipped app's too: `recent` as one object holding its own `recent_count` and contiguous numeric keys, `next_cursor`, `has_more`, and `{"removed": bool}`. FontDraft adds `fonts.families`, `fonts.status`, `fonts.activate` and `fonts.release`, and maps a second virtual host for the faces it serves: `webview_options::asset_hosts` is a list of host-to-folder mappings applied with `COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW`, because a font fetch from the UI origin to another virtual host is cross-origin. Navigation stays limited to `allowed_host`, so an asset host can be read from but never navigated to. Events the host emits: `host.storage_status`, `host.worker_status`, `host.degradation`, `host.document_open` (`host.cpp:3157`, the five-flat-field activation payload), `host.event.memory_warning` (`host.cpp:1283`) and `host.event.recovered` (`host.cpp:1630`).

- Lists in a bridge payload are objects with contiguous numeric string keys (`"0"`, `"1"`, ...) plus a count field named for the collection (`family_count`, `weight_count`), because protocol v1 carries no JSON arrays: `qcore-json` refuses an array and the protocol keeps that refusal. The keys run contiguously from `"0"` with no gaps and the count is mandatory, so a reader walks `0..count-1` and never guesses where a list ends. Every list a payload carries uses this shape. Adding a real array would change the contract every host and worker already speaks, so it needs its own order and its own register entry: ORDER 66 section 2.3 weighed an opt-in `qcore-json` array for the font panel and deferred it (REG-179).
- Pure state machines: `lifecycle` (created, starting, running, shutting_down, stopped, failed; seven legal transitions), `recovery` (renderer failure reloads, third failure in 60 s shows the fallback page, browser-process failure exits 4), `security_policy` and its predicates.
- `storage_runtime::open({root, migrations, max_schema_version, cache})` opens the whole stack in a fixed order: secure root, instance lock, journal, settings, rollback guard, database plus migrations, cache. Accessors: `settings()`, `database()`, `cache()` (null when degraded), `journal()`, `rollback_guard()`, `revocation_store()`, `host_identity_secret()`. Unrecoverable failures return the original storage error (the host exits); recoverable ones succeed and add a note to `state().degraded_notes`. `host_migrations()` is the host's schema (version 2: `host_meta` from v1, `recent_projects` from v2), and `kHostSchemaVersion` is that version, which `storage_runtime_options::max_schema_version` defaults to. Threading: one thread.
- `worker_supervisor::create(options)` then `start()`, `wait_first_outcome(timeout)`, `call(type, payload, callback)`, `status()`, `stop()`. It launches the worker in a job object, verifies the worker binary before every launch, connects over a per-supervisor pipe, handshakes with a per-launch session token, proves liveness with `worker.ping`, and restarts with bounded backoff (5 restarts, 250 ms doubling to 5 s, stability reset after 10 s). `worker_state`: stopped, starting, running, restarting, failed, stopping. `failed` is terminal until `start()` again.
- Worker binary trust: with `require_signed_worker` true (default) a worker is trusted if its SHA-256 matches the build-generated pin (`qassimz_worker_digest.h`, no certificate needed) or if Authenticode matches `worker_signer_thumbprint`. A worker that matches neither fails with `kSecurityWorkerIntegrityMismatch` (2020); if no pin and no thumbprint exist, `kSecurityNotConfigured` (2009). A `worker-manifest.json` plus `.sig` beside the exe is verified when present. Verification failure is terminal: nothing spawns and no restart budget is used. Setting `require_signed_worker = false` is for tests and embedders with their own verification, and the supervisor logs the opt-out.
- Startup hops: the chain logs one `startup hop: <name> elapsed_ms= step_ms=` line per step - `environment requested`, `environment created`, `controller requested`, `controller created`, `navigation requested`, `navigation completed` - so a stalled start can be placed between the call being issued and its callback arriving rather than only at the step that finished last. The same timings are in `startup_status_snapshot().progress.hops`.
- Startup deadline: `host_options::startup_deadline` (default 120 s, `kDefaultStartupDeadline`) fails a start that has not settled, naming the stalled hop. The verdict is delivered when the UI thread returns to its message loop: the deadline is a `WM_TIMER`, so a WebView2 call that blocks the UI thread delays the verdict until it returns (measured 26.4 s for a 20 s deadline in CI run 48863195940, `startup hop: controller created elapsed_ms=26448`). It is a bound on a stalled start, not a hard interrupt of a blocking call.

### Bridge event: `host.result_ready` (reserved at E0, 2026-12-12; emitted at E1)

The frame path from the render engine to the page needs one bridge message and one URL route. The route is frozen in `docs/QCORE_BULK_TRANSFER_DESIGN.md` section 6. The message is frozen here.

**Emitted, never accepted.** `host.result_ready` is an outbound event only: it is not in the request allowlist, so a page that sends it gets protocol v1's `unknown_type` rejection. It is emitted only by a host built with `host_options::enable_first_frame`, once a first-frame result is complete. The shipped app enables that option and also registers `host.select_first_frame` (empty payload, no arguments: the host opens its own native file dialog and never accepts a renderer-supplied path; it replies `{"queued": bool}`, meaning queued, not selected) and emits `host.first_frame_failed` and `host.first_frame_cancelled` (empty payloads, mutually exclusive, never followed by `host.result_ready`) so the page can stop waiting. `--selftest-first-frame` additionally registers `host.selftest_first_frame` and `host.selftest_first_frame_verdict`, which exist only for the CI smoke on the staged package.

- Direction: host to page, an event through `emit_event`. It is not an inbound type, so it is not in the request allowlist and a page cannot call it.
- Payload, all seven fields always present, no arrays (protocol v1 carries none). The shape is fixed rather than conditional for the reason `host.document_open`'s five flat fields are: that payload's test asserts the exact key set, which is what stops a sixth field appearing unnoticed, and a payload whose keys depend on its content cannot be pinned that way. A future test pins these seven the same way.
  - `transfer_id` (string, 32 lowercase hex): the id the route carries, and the only thing the page needs to build the URL.
  - `url` (string): `https://<allowed_host>/results/<transfer_id>`, same origin as the page, so an `<img src>` or a `fetch` needs no CORS.
  - `mime` (string): the media type of the bytes, for example `image/png`.
  - `byte_size` (integer): the exact number of bytes the route will serve.
  - `width`, `height` (integers): pixel dimensions, both 0 when the result is not an image.
  - `frame_number` (integer, always present): the frame this result belongs to, and `-1` when the result is not a frame. `-1` is a sentinel, not an index: a consumer must not read it as frame zero, and any value below zero means there is no frame for this result.
- Ordering: the event is emitted only after the bytes are complete and registered with the host, so a page that fetches `url` on receipt finds them. A transfer that ends in `kBulkTooLarge` (1019), `kBulkQuotaExceeded` (1020), `kBulkPeerGone` (1021), `kBulkCancelled` (1022), `kBulkInvalidDescriptor` (1023) or `kBulkIoFailed` (1024) emits no event; that failure reaches the page through the existing error path, not through this type.
- The route's own errors are HTTP, not bridge codes: an unknown, expired or never-registered `transfer_id` answers 404 with an empty body and no bytes. The host never serves a path it did not register.
- No pixels cross the bridge in either direction. The bridge carries the URL and the metadata above; the bytes arrive in the renderer through the host's `WebResourceRequested` interception.

## 5. Worked example: storage and a supervised worker

This composes `storage_runtime` and `worker_supervisor` directly (Windows). It is what `host::create` does internally with `enable_worker` and `storage_root` set. If you only need the shipped behavior, set those two options on `host_options` and skip this.

```cpp
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "qcore/host/storage_runtime.hpp"
#include "qcore/host/worker_supervisor.hpp"
#include "qcore/logging.hpp"
#include "qcore/security/process_hardening.hpp"

namespace host = qcore::host;

int run_app(const std::filesystem::path& data_root,
            const std::filesystem::path& worker_exe) {
  // 1. First thing in main: restrict DLL search. Fail closed.
  if (!qcore::security::harden_dll_loading(
           qcore::security::dll_search_scope::system32_and_application_dir)
           .has_value()) {
    return 1;
  }

  qcore::logging::logger log;  // console + debugger sink by default

  // 2. Open storage. Unrecoverable errors mean: show the error and exit.
  host::storage_runtime_options storage_options;
  storage_options.root = data_root;                  // created and locked down
  storage_options.migrations = host::host_migrations();
  storage_options.max_schema_version = 1;
  auto opened = host::storage_runtime::open(storage_options);
  if (!opened.has_value()) {
    // error().code is e.g. kStorageAlreadyRunning (3003) for a second instance.
    log.fatal(opened.error().to_string(), "app");
    return 1;
  }
  std::unique_ptr<host::storage_runtime> storage =
      std::move(opened).take_value();
  for (const std::string& note : storage->state().degraded_notes) {
    log.warning(note, "app.storage");  // e.g. cache disabled, settings from backup
  }

  // Use storage: settings are single-thread owned, so stay on this thread.
  storage->settings().set_string("last_user", "ahmed");
  if (!storage->settings().save().has_value()) {
    log.error("settings save failed", "app.storage");
  }

  // 3. Start the worker. Signed-worker verification stays ON (the default);
  //    it needs the storage's rollback guard.
  host::worker_supervisor_options worker_options;
  worker_options.worker_exe = worker_exe;
  worker_options.rollback_guard = &storage->rollback_guard();
  worker_options.revocation_store = &storage->revocation_store();
  worker_options.logger = &log;
  if (auto secret = storage->host_identity_secret(); secret.has_value()) {
    const auto bytes = secret.value().bytes();
    worker_options.pipe_name_seed.assign(bytes.begin(), bytes.end());
  }

  auto created = host::worker_supervisor::create(std::move(worker_options));
  if (!created.has_value()) return 1;
  std::unique_ptr<host::worker_supervisor> worker =
      std::move(created).take_value();

  if (!worker->start().has_value()) return 1;
  auto first = worker->wait_first_outcome(std::chrono::seconds(10));
  if (!first.has_value() ||
      first.value().state != host::worker_state::running) {
    // The worker is a degradable feature: report and continue without it.
    log.warning("worker not running", "app.worker");
  }

  // 4. Talk to the worker. The callback runs on the supervisor's pump
  //    thread, so hand results to your own thread instead of touching
  //    single-thread state (storage, UI) from inside it.
  std::mutex mutex;
  std::condition_variable done_cv;
  bool done = false;
  std::vector<std::uint8_t> reply;
  bool ok = false;

  const std::vector<std::uint8_t> payload{'h', 'i'};
  worker->call("worker.ping", payload,
               [&](qcore::result<std::vector<std::uint8_t>> outcome) {
                 std::lock_guard<std::mutex> lock(mutex);
                 ok = outcome.has_value();
                 if (ok) reply = outcome.value();
                 done = true;
                 done_cv.notify_one();
               });
  {
    std::unique_lock<std::mutex> lock(mutex);
    done_cv.wait_for(lock, std::chrono::seconds(10), [&] { return done; });
  }
  // The callback fires exactly once per call(). On failure the code is one of
  // kIpcTimeout (1010), kIpcNotConnected (1011), kIpcUnauthorized (1009), ...
  // `worker.ping` echoes its payload, so `reply` equals `payload` when ok.

  // 5. Ordered shutdown: worker first, storage last.
  static_cast<void>(worker->stop());
  static_cast<void>(storage->record_clean_shutdown());
  static_cast<void>(storage->shutdown());
  return ok ? 0 : 2;
}
```

Notes on the example:

- `worker.ping`, `worker.shutdown`, and `image.open_document` are the three request types the production worker answers. `image.open_document` takes a strict UTF-8 JSON object payload `{"path": "<absolute path, UTF-8>"}` (path <= 32767 bytes) and returns a flat UTF-8 JSON object carrying either the document header and depth-first layer metadata (`ok: true`, bounded to 60 KiB) or a named error (`ok: false`, `code`, `message`). `demo.*` types exist only in `QASSIMZ_TESTING` builds and answer `unknown_type` otherwise. Any other worker request type needs a handler registered in the worker app (`apps/qassimz-ipc-worker`).
- The supervisor delivers the per-launch session token and the host PID to the worker through its environment, never on the command line. You do not pass either.
- To run with the shipped host instead: fill `host_options` (`app_id`, `window.title`, `storage_root`, `enable_worker = true`, `on_degraded`), call `host::host::create`, then `run()`. See `apps/qassimz-host/src/main.cpp`.


---

## `qcore-image` (Layered Document Model & Image Format Codecs — ORDER 56, REG-055)

Headers under `engine/qcore-image/include/qcore/image/`:

- `document.hpp`: `image_document`, `layer`, `layer_mask`, `text_layer_data`, `adjustment_layer_data`, `layer_effect`, `preserved_block`, `color_mode`, `bit_depth`, `layer_kind`, `blend_mode`, `format_id`, `validate_document`.
- `format_errors.hpp`: error codes `6001`–`6008` (`kInvalidDocument`, `kBadFormat`, `kUnsupportedFeature`, `kLimitExceeded`, `kCompressionError`, `kReadOnlyDocument`, `kRecognisedNotRendered`, `kTruncatedDocument`).
- `png.hpp`: `decode_png`, `encode_png` (8/16-bit, alpha, Adam7 interlaced read, pinned `zlib` 1.4).
- `jpeg.hpp`: `decode_jpeg`, `encode_jpeg` (from-scratch baseline/progressive decode, baseline encode, restart markers, 4:4:4/4:2:0, verbatim Exif & ICC; unmodified save is an explicit pass-through returning `doc.original_bytes`).
- `psd.hpp`: `decode_psd`, `encode_psd`, `decode_psd_layer_block`, `encode_psd_layer_block` (PSD v1 & PSB v2 64-bit, 8/16-bit integer & 32-bit IEEE-754 float, RGB/Grayscale/CMYK/Lab, `Lr16`/`Lr32`, flattened Section 5 read + real composite export, Phases A–C, verbatim preserved blocks).
- `tiff.hpp`: `decode_tiff`, `encode_tiff` (baseline stripped/tiled + Photoshop layered tag `37724`).
- `ora_pdn.hpp`: `decode_ora`, `encode_ora`, `decode_pdn`, `encode_pdn` (OpenRaster & Paint.NET).
- `kra_xcf.hpp`: `decode_kra`, `encode_kra`, `decode_xcf`, `encode_xcf` (Krita & GIMP XCF v000–v023 with 64-bit pointers and RLE/zlib tiles).
- `svg.hpp`: `import_svg` (shapes and paths only, including curve commands `C/S/Q/T/A` and relative `h/v`; no text layout; always `read_only = true` with visible warnings and verbatim preservation of unrepresented elements).
- `pdf.hpp`: `import_pdf`, `export_pdf` (structural import with Flate-stream page content, no font rendering, no placed images, plus minimal PDF 1.4 export writer).
- `identify.hpp`: `identify_format`, `is_preserve_only_format`, `preserve_unrendered_format`, `open_image_document` (bounded <= 64 KiB magic-byte identification; EPS/AI/INDD/Camera RAW return `kRecognisedNotRendered` without parsing).

### Decode layer (ORDER 55, REG-160)

- `decode.hpp`: `decode(path, options)`, `decode_bytes(bytes, options)`, `decode_options`, `source_format`, `decoded_image`.
- Output format: always `pixel_format::rgba16_unorm_premul` in the sRGB working space (`pixel.hpp`). The source profile bytes stay available verbatim through `embedded_profile()`; `assumed_srgb()` says whether the pixels were taken to be sRGB without a profile.
- `decode_options`: `max_decoded_bytes` (default 268435456), `max_dimension` (default 300000), `first_frame_only` (default true; a multi-frame container reports the true `frame_count()` and decodes frame 0, and asking for every frame returns `kImageMultiFrameUnsupported`), `apply_orientation` (default false: pixels are stored as they are and the EXIF/TIFF orientation is only reported), and `now` (clock used by the decode time budget, injected by tests).
- Limits (`src/limits.hpp`, mirrored by the defaults above and static-asserted so they cannot drift): `kImageMaxDimension` 300000, `kImageMaxDecodedBytes` 268435456, `kImageMaxFramesRead` 1, `kImageDecodeTimeBudgetMs` 2000, `kImageMaxFileBytes` 1073741824.
- Error codes used by the layer (partition `4012`-`4020`): `4012` unsupported format, `4013` truncated file, `4015` decoded size past the limits, `4020` decode failed, including a codec that reports a bad format or a feature it does not implement. A codec's own `6001`-`6008` codes never cross the API; `decode.cpp` maps them.
- Behaviour the layer owns: content sniffing, refuse-before-allocation header gates, structural truncation checks, document flattening (visible layers bottom first, normal blending, layer opacity, groups flattened in order), 8/16-bit and 32-bit float sample conversion, ICC transformation to sRGB, EXIF orientation reporting and optional application, and frame counting.

---

## `qcore-color` (Linear-Light Colour Pipeline, Presets & Still Encoders — ORDER 64 & 65, REG-154)

Headers under `engine/qcore-color/include/qcore/color/`:

- `errors.hpp`: error category `"qcore.color"`, codes `7001`–`7010` (`kUnknownEffect`, `kParameterOutOfRange`, `kMissingField`, `kUnsupportedSchemaVersion`, `kUnsupportedOutputFormat`, `kInvalidPreset`, `kInvalidImage`, `kEncodeFailed`, `kDecodeFailed`, `kInternal`).
- `colour_space.hpp`: `working_space` (`rec709`, `rec2100_pq`, `rec2100_hlg`), `kReferenceWhiteNits = 203.0F`, `linear_to_encoded`/`encoded_to_linear`, `linear_luma`, and 3x3 Bradford chromatic adaptation (`build_bradford_wb_matrix`, `apply_mat3`).
- `preset.hpp`: single-source-of-truth `effect_defs()` table for all 11 controls (`exposure`, `contrast`, `tone_range`, `white_balance`, `colour_intensity`, `curves`, `wheels`, `hsl_qualifier`, `vignette`, `grain`, `sharpen`), versioned JSON preset serializer/parser (`parse_preset`, `serialize_preset`, `validate_preset`), and built-in 12-preset catalogue (`catalogue_presets()`, `find_catalogue_preset`).
- `evaluator.hpp`: unclamped scene-linear `float32` RGBA `linear_image`, `linear_image_from_document`, and deterministic CPU pipeline evaluator (`evaluate_preset`).
- `encode.hpp`: `encode_output` supporting `png16`, `png8`, `tiff16`, `psd16`, `psd32f`, and `jpeg8` via `qcore-image`.

---

## `qcore-interchange` (Integer-Tick Timeline Interchange & Project Readers — ORDER 64 & 65, REG-154)

Headers under `engine/qcore-interchange/include/qcore/interchange/`:

- `errors.hpp`: error category `"qcore.interchange"`, codes `5001`–`5010` (`kMalformedContainer`, `kCrcMismatch`, `kSizeMismatch`, `kLimitExceeded`, `kMalformedXml`, `kMalformedJson`, `kUnsupportedVersion`, `kMissingField`, `kInvalidTime`, `kInternal`).
- `model.hpp`: exact integer-tick timeline model (`kTicksPerSecond = 254,016,000,000`, zero float time), `timeline_project`, `sequence`, `track`, `clip_item`, `transition_ref`, `marker`, `media_ref`, `bin`, `effect_ref`, and explicit `import_report` (`understood_count` + `dropped` findings).
- `xml_dom.hpp`: bounded untrusted-input-safe XML DOM parser (`kMaxXmlNodes = 250,000`, `kMaxXmlDepth = 64`, `kMaxXmlStringBytes = 4 MiB`).
- `formats.hpp`: `read_xmeml`/`write_xmeml` (FCP7 XMEML v4/v5), `read_otio`/`write_otio` (OpenTimelineIO JSON), `read_fcpxml` (FCPXML 1.9–1.11, read-only), `read_edl`/`write_edl` (CMX 3600), `read_fcproj` (`format: "filmcraft.project"`, read-only, refuses `schema_version > 1`), `read_qdproj`/`write_qdproj` (native `.qdproj`, `format: "qassimz.qdproj"`, pretty-printed UTF-8 JSON with embedded `qcore-color` presets & effects, refuses `schema_version > 1`), and `read_prproj`/`write_prproj` (Premiere Pro `.prproj`, gzip CRC-32 + ISIZE verified before XML parse, 64 MiB cap, refuses `Version > 3`, Lumetri Color mapping, lossless round-trip editing preserving unknown classes/base64 blobs + fresh export).
## `qcore-json` Opt-In Array Support (ORDER 64 & 65, REG-159)

Arrays are off by default and a caller that needs them asks for them, so `qcore-host` bridge v1 messages and `qcore-storage` settings keep the strict contract they had.

- `parse_options{.allow_arrays = false}` is the default. `json::parse(text)` then fails with `bad_json: arrays are not supported` as soon as a value starts with `[`; the rejection is loud, never a silent drop.
- `parse_options{.allow_arrays = true}` parses arrays as a real kind: `value::kind::array`, built with `value::array(array_type)`, tested with `is_array()`, read with `as_array()` (aborts on the wrong kind like the other accessors, so check `is_array()` first). Elements keep their order.
- An element can be any value: number, string, boolean, null, object or another array, and an array can sit inside an object. `{"effects":[{"id":"exposure","stops":1.5}]}` round-trips unchanged.
- Malformed arrays are rejected with `bad_json: ` messages, never repaired: a trailing comma (`[1,]`), a missing comma (`[1 2]`) and an unterminated array (`[`) all fail.
- Arrays count against `kMaxJsonDepth` (32) exactly like objects, so 40 nested `[` fails with `bad_json: maximum JSON depth exceeded`.
- `to_string()` serialises arrays compactly and byte-exactly, empty array included: `[1,"two",true,null,[]]` round-trips to the same text.

## qcore-fonts

`engine/qcore-fonts` is the font library: it parses the published `index.json`,
verifies content hashes, and will own activation (ORDER 66). It is L3 and links
`qcore-base`, `qcore-json`, `qcore-logging`, `qcore-storage` and `qcore-security`.
`qcore-storage` is the quota-bounded cache the store is built on. `qcore-security`
is a direct include, not a new library in the build: `qcore-storage` already links
it PUBLIC, and its SHA-256 is the only way to check a font file against the hash
the index published, because `qcore-storage`'s own headers expose no hashing.

- `qcore/fonts/index.hpp` - the index model (`index_snapshot`, `family_entry`,
  `font_entry`, `excluded_entry`), `parse_index(text)` and `page_families(snapshot, cursor, limit)`.
  `parse_index` refuses a schema newer than `kSupportedSchema` (11003) and any
  other fault with `kFontsIndexInvalid` (11004) naming the first failing JSON
  path. It reads no clock and no file mtime: an index a host downloaded is
  parsed on content alone. The document must contain no JSON array anywhere,
  which is what `qcore-json`'s strict parser enforces for every other engine
  format too. The tables live behind one pointer inside `index_snapshot` and are
  reached through const accessors (`families()`, `fonts()`, `excluded()`,
  `schema()`, `library()`, ...), so a snapshot moves by moving a pointer and
  copying one copies the whole library: take a `const&`.
- `qcore/fonts/source.hpp` - `source`, the transport interface, and
  `file_source`, a directory on this machine. There is no HTTP client in the
  engine (ORDER 66 section 6.2): the host fetches the index over https from
  the library base URL (`kLibraryBaseUrl` in `apps/fontdraft/src/main.cpp`,
  today the interim GitHub Pages host), writes it into the app cache, and
  hands this module a path. `http_source` arrives with `qcore-net` (ORDER 67) and changes nothing
  above the interface. A path that escapes the root, or is absolute, is
  refused (11011) before the filesystem is touched.
- `qcore/fonts/store.hpp` - `font_store`, the local font store. The bytes live in
  a `qcore::storage::cache` keyed by their SHA-256, quota-bounded at 2 GB
  (`kDefaultStoreQuotaBytes`), integrity-checked on every read and evicted LRU,
  so the store keeps one copy of a file and the quota means what it says.
  `put` hashes the bytes before writing and refuses a mismatch (11006); `read`
  reports a miss as 11005 and a corrupt entry as 11008, the cache having erased
  it already. A cache entry carries a header and cannot be served to the UI, so
  `materialise` copies the verified payload to
  `<store>/served/files/<aa>/<sha256>.<ext>` - the same relative path the index
  names, which the host maps as a static virtual host root - and `release`
  removes that copy again while the cached payload stays. No mtime is read
  anywhere: verification is content hashes only.
- `page_families` exists because a full library does not fit the 64 KiB bridge
  message; families are ordered by id and the cursor is the last id returned.

---

## `qcore-audio` (the audio engine: formats, buffers, mix bus, metering — audio Stage A, REG-190)

Headers under `engine/qcore-audio/include/qcore/audio/`:

- `errors.hpp`: error category `"qcore.audio"`, block `12001`-`12099`, codes `12001`-`12012` (`kAudioInvalidSampleRate`, `kAudioInvalidChannelLayout`, `kAudioUnsupportedSampleFormat`, `kAudioBufferShapeMismatch`, `kAudioBufferMisaligned`, `kAudioLayoutMismatch`, `kAudioFrameCountMismatch`, `kAudioSampleRateMismatch`, `kAudioGainOutOfRange`, `kAudioNonFiniteSample`, `kAudioSampleIndexOutOfRange`, `kAudioBlockOverflow`). A null `mix_input::buffer` is the common `kInvalidArgument`, carried in this category.
- `sample.hpp`: `sample_format` (`f32`, `s16`), `bytes_per_sample`, `kS16FullScale` = 32768, and the conversion pair `s16_to_f32` / `f32_to_s16`. Float samples are normalised to [-1, 1] with +1.0 as full scale. The integer side divides by 32768, so -32768 is exactly -1.0 and +32767 is one step short of it; the float-to-integer direction rounds half away from zero, clips at both ends, and defines the cases a cast leaves undefined (NaN becomes 0, +infinity 32767, -infinity -32768).
- `channel_layout.hpp`: `channel_layout` (`mono`, `stereo`, `surround_5_1`, `surround_7_1`) and `channel_count`. The channel order per layout is fixed in the header and is not a caller's choice: mono C; stereo L R; 5.1 L R C LFE Ls Rs; 7.1 L R C LFE Ls Rs Lrs Rrs.
- `buffer.hpp`: `audio_buffer` (format, layout, `sample_rate`, `frames`, `data`, `sample_count`, interleaved, owning nothing), `validate(buffer)`, `audio_block` (a buffer plus the `start_frame` it begins at), `end_frame(block)`, `validate(block)`, `sample_at(buffer, frame, channel)`. `kMinSampleRate` 8000 and `kMaxSampleRate` 384000. `validate` refuses, in this order, a rate outside that range, an unknown layout, an unknown format, a shape that does not describe the memory (non-positive frames, a frame count whose product overflows, `sample_count` that is not frames times channels, null data), and a data pointer not aligned for the sample size. A block may start at a negative frame, because a block is a window on a stream and not an index into an array; its end is refused when the sum leaves int64.
- `mixer.hpp`: `mix_input` (a buffer and a linear gain) and `mix(destination, span<const mix_input>)`, which writes `destination = sum(input * gain)`. The bus is f32 only and does not clamp: an integer buffer is refused rather than summed with an accumulator nobody defined, and a value past full scale stays past it so the overdrive reaches the meter meant to show it. Every input is validated before a sample is written, so a refused mix leaves the destination exactly as it was, and no inputs at all is silence. Layout, frame count and sample rate must match the destination exactly: up-mixing, resampling and a partial bus are later stages, not guesses.
- `meter.hpp`: `channel_meter` (peak, RMS), `meter_reading` (up to `kMaxMeterChannels` = 8 channels, `channel_count`, `frames`), `measure(buffer)` and `db_from_linear(linear)`, with `kSilenceDb` = -144.0 dB as the floor for silence. Squares accumulate in double; a NaN or infinite sample is refused with the frame and channel that carried it, because a peak of NaN compares false against every threshold downstream.

Stage A deliberately carries no codec, no file I/O and no playback device. A decoder and a device backend are later stages, and neither belongs inside the types above.

---

## `qcore-video` (the video engine: the owning frame, the request/response pair, the frame cache, the decode scheduler, the decoder backend seam, the driver and the buffer pool — video Stage A REG-192, Stage B REG-193, Stage C REG-195)

Headers under `engine/qcore-video/include/qcore/video/`. This module adds no second frame type: the frame type the engine speaks is `qcore::media::frame_desc`, and `frame` is only the owner of the bytes behind one.

- `errors.hpp`: error category `"qcore.video"`, block `14001`-`14099`, codes `14001`-`14018` (`kVideoInvalidRate`, `kVideoInvalidFrameNumber`, `kVideoFrameShapeRefused`, `kVideoFrameTooLarge`, `kVideoFrameTooLargeForCache`, `kVideoDuplicateRequest`, `kVideoUnknownRequest`, `kVideoResponseMismatch`, `kVideoTimestampMismatch`, `kVideoPendingLimitReached`, `kVideoSequenceMismatch`, `kVideoInvalidSchedulerOptions`, `kVideoBackendRefused`, `kVideoBackendEndedEarly`, `kVideoBackendStalled`, `kVideoBackendFailed`, `kVideoAllocationFailed`).
- `frame.hpp`: `frame_shape` (width and height together), `kMaxFrameBytes` 268435456 (the same cap `qcore-image` puts on one decoded buffer), and `frame`: `create(format, shape)` for packed rows and `create(format, shape, stride)` for a padded producer, plus `format`, `shape`, `width`, `height`, `stride`, `size_bytes`, `bytes`, `mutable_bytes` and `view()`. `view()` returns the `media::frame_desc` over the frame's storage, and `view() const` returns the read-only `frame_view` (the same numbers with a const data pointer), which is the only view a shared frame offers. `create` runs `media::validate` over exactly that descriptor before it hands the frame out, so what leaves this module is a descriptor qcore-media accepts. Move-only: two owners of one buffer would each believe they could write to it. `create` refuses a shape whose byte count exceeds the cap (14004) before allocating, and a shape `media::validate` refuses (14003), including a stride shorter than a row or not a whole number of pixels. `create_uninitialised` is the same layout without the zero fill, for a decoder that writes every byte before anybody sees the frame; every other caller uses `create`, which zeroes.
- `request.hpp`: `frame_request` (request id, sequence id, frame number, rate, format, shape) and `frame_response` (the same three identities, `presentation_ticks`, the image), plus `validate(request)`, `ticks_for_frame(frame_number, rate)` and `make_response(request, image)`. This is the pair a host and a worker exchange; it is a value pair, not a bridge message, so the scheduler can be tested with no envelope and no thread. Time is `qcore::media::time`: a position is int64 ticks at `kTicksPerSecond`, a rate is `rational_rate`, and the timestamp is `frames_to_ticks` at the request's rate. `make_response` computes the timestamp itself rather than taking one from the caller, and refuses an image whose format or shape is not the request's (14008).
- `frame_cache.hpp`: `frame_key` (sequence, frame number, and the exact format and shape asked for) and `frame_cache(max_bytes)`. The eviction rule is written out in the header as six numbered rules: a hit is a use; `contains` is not; replacing a present key is not an eviction; a new key, and a replacement whose frame is larger, evict least-recently-used entries until the admitted frame fits; a frame larger than the whole budget is refused (14005) and evicts nothing; and recency is a strictly increasing counter, so the order is total and a test can assert it. `insert` also refuses a frame whose shape is not the key's (14003) and a null frame (`kInvalidArgument`). `find` hands out `std::shared_ptr<const frame>` and `insert` takes one: a cached frame has more than one holder by construction, so the compiler, not a header comment, is what stops a holder writing pixels another holder is reading.
- `scheduler.hpp`: `scheduler_options` (`cache_bytes`, `max_in_flight` 4, `max_pending` 4096 with `kMaxPendingRequests`) and `decode_scheduler`, which is created through `decode_scheduler::create(options)` (refusing a `max_in_flight` or `max_pending` of zero, 14012): `submit`, `next_request`, `deliver`, `take_ready`, with `pending`, `in_flight`, `ready` and `cache()` for inspection. Requests leave in ascending frame number at most `max_in_flight` at a time; a request whose frame is cached is answered from the cache and never handed out; finished frames are handed back in ascending frame number, held while any lower-numbered request is still queued or in flight; and a response whose `presentation_ticks` is not `frames_to_ticks(frame_number, rate)` is refused (14009) rather than passed on. One scheduler serves one sequence, which is what makes "the next frame" a single answer. A delivery commits before it releases: the frame is stored in the cache and queued for the caller first, and the request leaves the in-flight set last, so a failure while committing leaves the request deliverable rather than losing the frame. `return_to_queue(request)` is the undo for a hand-off that failed: `next_request()` moves a request into the in-flight set before the caller has done anything with it, so a caller whose backend refused the request puts it back, and a request that is not in flight is ignored. It returns a `result<void>` because growing the queue can fail: a `bad_alloc` is reported as 14018 rather than escaping, and the request is left in flight so a failed undo is still a no-op. `submit` reports the same code for the same reason.
- `pool.hpp`: `buffer_layout` (format, shape, stride), `pool_options` (`max_bytes` defaulting to `kMaxFrameBytes`, `max_buffers` 8) and `frame_pool`, created through `frame_pool::create(options)`, which refuses a budget or a count of zero (14012): `acquire(format, shape[, stride])` hands out a `std::shared_ptr<frame>`, and `free_count`, `free_bytes`, `live_count`, `created`, `reuses`, `max_bytes`, `max_buffers` and `clear()` are for inspection and for tests. The pool is safe to use from any thread and synchronises itself (REG-230): one internal lock guards the free list, the budget and the counters, because the release runs on whichever thread drops the last holder and no caller contract could cover that. The five counters and `clear()` take the lock and are therefore not `noexcept`. The five rules are written out in the header: a buffer is keyed by its exact layout; a free buffer of that layout is handed out uninitialised and counted as a reuse; with no free buffer one is created unless the byte budget or the buffer count would be exceeded, and free buffers are dropped oldest first only for a buffer that could fit, so a refusal is a no-op (14017); a buffer returns to the pool when its last holder releases it, through a deleter the pool owns; and a returning buffer that no longer fits is dropped rather than kept. What the pool buys is stated with its measurement rather than as a slogan: a reused buffer costs the decoder write and nothing else at every size, while what a fresh mapping costs depends on the allocator and the kernel, and the Windows figure is owed (REG-195).
- `backend.hpp`: `backend_state` (`running`, `ended`, `failed`), `backend_status` (`state`, `accepting`, `error_code`, `message`), `backend_event` (`state` plus an optional `frame_response`), the abstract `decode_backend` (`submit`, `poll`, `status`), and `make_reference_backend(reference_options)` with `reference_fault` (`none`, `reverse_order`, `wrong_timestamp`, `stop_silently_after_two`, `end_early`, `fail_after_one`). The seam is a pull interface with an explicit terminal state and no clock: no wall-clock timeout and no poll-count bound anywhere in it, because a real guard against a hung decoder is a host concern above the seam. A backend that stops without reporting `ended` or `failed` has broken the contract. The reference backend decodes nothing and fills each frame with a pattern derived from the frame number, so a test can prove the frame it took out of the pipeline is the one the backend produced.
- `driver.hpp`: `decode_driver`, created through `decode_driver::create(options)`, which owns a `decode_scheduler` and borrows a backend for one `pump()`: it hands out every request the scheduler will hand out, then takes every frame the backend has, then checks the state. A backend that reports `ended` with requests submitted to it and unanswered is 14014; a backend that has stopped accepting work with requests submitted to it and unanswered is 14015; a backend that reports `failed` is 14016 with the backend's own code in the text. A backend that is still accepting work and still answering nothing is not an error here: that is a slow decoder, and the guard for it is a clock, which belongs to the host.

Stage A deliberately carries no container parsing, no decoder binding, no GPU surface and no audio sync. It does not decode, thread, time or decide how far ahead to read: `next_request()` is the hand-out, `deliver()` is the hand-back, and the caller owns the loop in between. Stage B adds the seam a decoder will sit behind and one portable reference backend, and still binds no real decoder: choosing one is an architecture decision that has not been made. Stage C adds the buffer pool a decoder takes its frames from, with the measurement of what reuse is worth and the platform it is still owed for; nothing wires the pool into the driver yet, because the decoder that would need it does not exist.

## `qcore-text` (the text engine: styles, glyphs, shaped runs, lines — ORDER 68 Stage A, REG-194)

Headers under `engine/qcore-text/include/qcore/text/`:

- `errors.hpp`: error category `"qcore.text"`, block `13001`-`13099`, codes `13001`-`13008` (`kTextInvalidStyle`, `kTextInvalidUtf8`, `kTextUnsupportedScript`, `kTextUnsupportedFeature`, `kTextShapingUnavailable`, `kTextShapingFailed`, `kTextMetricOverflow`, `kTextInternal`). A negative line metric is the common `kInvalidArgument`, carried in this category. Codes `13003`, `13004` and `13006` are reserved for the shaping stage; no Stage A path returns them.
- `style.hpp`: `direction` (`left_to_right`, `right_to_left`, `automatic`), `style` (family, `size_26_6`, weight, italic, direction, language), `kFixedPointScale` = 64, `kMaxSize26_6`, `kMinWeight`/`kMaxWeight`, and `validate_style(style)`. Sizes and advances across the module are 26.6 fixed point, the unit FreeType and HarfBuzz both speak. The default family is IBM Plex Sans Arabic at 16 points, weight 400, language `"ar"` (owner decision D5). `validate_style` is the one place a style is judged: a size outside 1..`kMaxSize26_6`, a weight outside 100-900, or an empty family or language name is `kTextInvalidStyle`.
- `glyph.hpp`: `glyph` (`glyph_id`, `cluster`, x/y advance and offset in 26.6 fixed point). A glyph is numbers only and owns no pixels; the default `glyph_id` 0 is `.notdef`, so a default glyph is the missing-glyph box rather than a plausible letter. Rasterising a glyph is a later stage.
- `shaped_run.hpp`: `shaped_run` (a vector of `glyph`, a direction, and a `style` snapshot carried by value), `width_26_6(run)`, and `shape(text, style)`. The width sums x advances wide, so a long run cannot wrap the total; offsets move a glyph, not the pen, and do not count. `shape` judges in order: a style `validate_style` refuses is `kTextInvalidStyle`, bytes that are not well-formed UTF-8 (stray continuations, overlong forms, surrogate halves, code points past U+10FFFF) are `kTextInvalidUtf8`, and any other non-empty input is `kTextShapingUnavailable` until Stage B. An empty string shapes to an empty run carrying the style snapshot and its direction — empty text is a normal state, never an error.
- `line.hpp`: `line` (a vector of `shaped_run` plus ascent, descent and leading in 26.6 fixed point), `width_26_6(line)`, `height_26_6(line)`, and `make_line(runs, ascent, descent, leading)`. `make_line` refuses a negative metric with the common `kInvalidArgument` and a height past the int32 range with `kTextMetricOverflow`, computed wide rather than wrapped. Breaking text into lines is a later stage (greedy breaking for v1, owner decision D4); Stage A carries the type a breaker will produce.

Stage A deliberately opens no font, links no shaping engine and produces no glyph. FreeType (FTL) and HarfBuzz (MIT) are approved as statically linked dependencies for Stage B (owner decisions D1-D6, answered "as written"); there is no ICU, bidi is implemented in-house from the Unicode algorithm in a later stage, and the Unicode version is recorded with its SHA-256 when Stage D starts.

---

## `qcore-app` (the suite app registry: manifests, per-app paths)

Header `engine/qcore-app/include/qcore/app/app_registry.hpp`, namespace `qcore::app`. It may include `qcore-base` and `qcore-json` headers. Its layer is unassigned pending the owner decision (`docs/QCORE_LAYERS.md` §6); this page does not decide it.

- `app_category`, `maturity_level`, `app_status`: the classification enums an app descriptor carries.
- `app_descriptor`, `app_paths`: the manifest record and the per-app path set resolved from it.
- `app_registry`: the registry that validates descriptors and resolves per-app paths.

---

## `qcore-render` (the render graph compiler and tile cache — Stage A, REG-205)

Header `engine/qcore-render/include/qcore/render/render_graph.hpp`, namespace `qcore::render`. It may include `qcore-base` headers only.

- Error block `16001`-`16099`, codes `16001`-`16005` (`kRenderInvalidNode`, `kRenderCycleDetected`, `kRenderUnknownNode`, `kRenderTileBudgetExceeded`, `kRenderTileNotFound`).
- `node_kind`, `render_node`, `render_graph`: the acyclic render graph and its compiler; a cycle is refused (16002), never scheduled.
- `tile_key`, `tile_key_hash`, `tile_cache`: the bounded LRU tile cache; a tile past the budget is refused (16004), a missing tile is 16005.

Stage A compiles the graph and caches tiles on the CPU contract only; no GPU backend is bound yet.

---

## `qcore-metadata` (the XMP-class metadata packet — Stage A, REG-208)

Header `engine/qcore-metadata/include/qcore/metadata/xmp_store.hpp`, namespace `qcore::metadata`. It may include `qcore-base` and `qcore-json` headers.

- Error block `17001`-`17099`, codes `17001`-`17004` (`kMetadataInvalidKey`, `kMetadataInvalidRating`, `kMetadataInvalidLabel`, `kMetadataInvalidJson`), shaped by refusal kind; the rest of the block is free.
- `kMaxRating` = 5, `color_label`, `xmp_packet`: the shared packet — rating at most 5, a color label, deduplicated keywords, namespaced `prefix:name` properties, and a JSON round-trip.

Stage A deliberately carries no XMP/XML serialisation, no file embedding and no per-app schema.

---

## `qcore-vector` (the 2D Bezier path model — Stage A, REG-209)

Header `engine/qcore-vector/include/qcore/vector/vector_path.hpp`, namespace `qcore::vector`. It may include `qcore-base` headers only.

- Error block `18001`-`18099`, codes `18001`-`18003` (`kVectorInvalidCoordinate`, `kVectorEmptyPath`, `kVectorInvalidDimension`).
- `point2d`, `rect2d`, `segment_kind`, `path_segment`, `vector_path`: the path model with finite-coordinate validation, bounds calculation, a rect primitive, and deterministic SVG path serialisation.

Stage A is the model and its serialisation only; no rasteriser is bound yet.

---

## `qcore-livelink` (the Live Link session registry — Stage A, REG-210)

Header `engine/qcore-livelink/include/qcore/livelink/livelink_session.hpp`, namespace `qcore::livelink`. It may include `qcore-base` headers only.

- Error block `19001`-`19099`, codes `19001`-`19005` (`kLiveLinkInvalidEndpoint`, `kLiveLinkSelfLinkRejected`, `kLiveLinkNotFound`, `kLiveLinkInvalidHandoff`, `kLiveLinkRevisionRegression`).
- `kMaxFrameDimension` = 16384 and `kMaxHandoffBytes` bound a frame handoff descriptor; `link_kind`, `link_endpoint`, `frame_handoff_desc`, `link_snapshot`, `livelink_session`: the session registry with a monotonic revision guard — a revision that goes backwards is refused (19005), and a self-link is refused (19002).

Stage A is the registry and the handoff descriptors; no shared-memory transport is bound yet.

---

## `qcore-gpu` (the portable device contract: surfaces and a byte budget — Stage A, REG-202)

Header `engine/qcore-gpu/include/qcore/gpu/gpu_device.hpp`, namespace `qcore::gpu`. It may include `qcore-base` headers only.

- Error block `15001`-`15099`, codes `15001`-`15005` (`kGpuInvalidDescriptor`, `kGpuBudgetExceeded`, `kGpuResourceNotFound`, `kGpuSizeMismatch`, `kGpuUnsupportedBackend`).
- `backend_kind` names the backend (`cpu_fallback`, `d3d11`, `d3d12`); only `cpu_fallback` is implemented in Stage A.
- `texture_format`, `texture_desc`, `bytes_per_pixel` and `compute_surface_bytes` size a surface and refuse one above `kMaxSingleSurfaceBytes` (256 MiB) or above `kMaxSurfaceDimension` (16384).
- `cpu_gpu_device` creates, uploads to, reads back and destroys surfaces under a byte budget, and `budget()` reports the cap, the bytes in use and the live surface count.

Stage A binds no graphics API: there is no D3D11 or D3D12 code behind this contract yet.
