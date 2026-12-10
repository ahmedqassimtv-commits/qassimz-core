# QASSIMZ Core — Current Layer Status Correction

**Document type:** Audit companion to `QCORE_CURRENT_ENGINE_AUDIT_2026-12-10.md`. This is a current status snapshot, not a replacement architecture decision.
**Audited main:** `52c90ac5272e68ef26ed269426e52718344e2c60`
**Audit date:** 2026-12-10

This document corrects stale status statements in earlier architecture inventories. It does not change the dependency-layer decisions in ORDER 65.

## Current build membership

The root `CMakeLists.txt` currently adds these portable engine modules:

- `qcore-base`
- `qcore-logging`
- `qcore-security`
- `qcore-diagnostics`
- `qcore-ipc`
- `qcore-json`
- `qcore-storage`
- `qcore-fonts`
- `qcore-image`
- `qcore-color`
- `qcore-media`
- `qcore-audio`
- `qcore-video`
- `qcore-text`
- `qcore-project`
- `qcore-interchange`
- `qcore-doc`
- `qcore-plugin`

On Windows, the build additionally includes `qcore-host` and the host, worker, FontDraft, WebView smoke, and manual smoke applications. The README describes nineteen static libraries; count and target names should be taken from the current root build and module directories, not an older layer-map snapshot.

## Current status of modules previously shown as branch-only

| Module | Current status at audited main |
|---|---|
| `qcore-fonts` | Included in root CMake and README module inventory |
| `qcore-audio` | Included in root CMake and README module inventory; Stage A primitives only, no codec/file I/O/device output |
| `qcore-video` | Included in root CMake; Stage A/B request, frame, cache, scheduler, backend seam and driver; reference backend is synthetic |
| `qcore-media` | Included in root CMake; integer timebase, rates, timecode, frame descriptor |
| `qcore-project` | Included in root CMake; typed property/keyframe/object-reference model |
| `qcore-plugin` | Included in root CMake; registry, ABI and plugin boundary foundations |
| `qcore-codec` | Planned, not in root CMake |
| `qcore-gpu` | Planned/deferred, not in root CMake |
| `qcore-ml` | Planned/deferred, not in root CMake |

## How to read the older documents

- `QCORE_LAYERS.md` records an earlier inventory and should be treated as historical for module status. Its intended L0–L5 dependency rules remain useful unless superseded by a later owner decision.
- `FEATURES.md` explicitly pins its feature inventory to an earlier commit. It is not a current status report for the audited head.
- `ENGINE_CHANGE_REGISTER.md` is a historical change register. Use it for change provenance; use current source and build files for present membership.
- `ORDER-65.md` is a staged architecture proposal and owner-decision record. Its codec, GPU and ML triggers remain decisions to resolve, not implemented capabilities.

## Critical distinction

A module's presence in CMake means the module builds; it does not mean it provides a complete product feature. In particular:
- `qcore-audio` building does not imply audio decode or device playback.
- `qcore-video` building does not imply real video decode or playback.
- `qcore-interchange` representing clips/tracks does not imply timeline execution.
- `qcore-color` evaluating still images does not imply GPU-accelerated video grading.
