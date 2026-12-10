# QASSIMZ Product Maturity Levels & Adobe Parity Model

## Unified Maturity Scale (L0–L5)

Every QASSIMZ application is evaluated on the same objective scale. No product may be marketed or described as a professional Adobe alternative until it reaches at least **L4**.

| Level | Name | Exit Criteria |
|---|---|---|
| **L0** | Shell | Independent executable, App ID, manifest, settings/data paths, IPC worker profile, and CI smoke test pass. |
| **L1** | Basic Workflow | One complete end-to-end user journey works (import → edit → save native project → reopen → export) with zero mocks. |
| **L2** | Usable Alpha | Core toolset, full Undo/Redo, Autosave, Crash Recovery, corrupted-file tests, and golden-file regression tests. |
| **L3** | Production | Stable performance on real projects, documented format compatibility, accessibility, and Windows/Linux CI parity. |
| **L4** | Professional | GPU acceleration, color management (ICC/OCIO), plugin/extensibility support, automation, and large-project memory limits. |
| **L5** | Adobe-Class | Broad functional, workflow, performance, and interchange parity with its Adobe counterpart. |

## Four Levels of Functional Parity

1. **Task Parity:** Users can complete the same core creative tasks end-to-end.
2. **Workflow Parity:** Familiar concepts (Layers, Timeline, Tracks, Artboards, Masks, Keyframes, Adjustment Layers, Workspaces, Panels, History, Presets, Export Queue) without copying Adobe's UI pixel-for-pixel, branding, icons, or proprietary code.
3. **File Interchange Parity:** Gradual, explicitly documented import/export compatibility (see `FILE_COMPATIBILITY_POLICY.md`).
4. **Professional Grade:** Reliability, color accuracy, GPU pipeline, Live Link, shared libraries, and plugin ecosystem.

## Current Baseline Snapshot (`main`)

- `fontdraft`: **L1 (partial)**
- `photodraft`: **L0 (planned — backed by existing `qcore-image`, `qcore-color`, `qcore-doc`, `qcore-text`)**
- Remaining user apps: **Unmerged / Planned (L0 pending Wave schedule)**
- `qassimz-core`: **Active shared C++20 platform (19 engine modules)**
