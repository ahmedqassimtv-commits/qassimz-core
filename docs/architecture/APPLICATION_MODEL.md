# QASSIMZ Application Model & Ecosystem Architecture

## Five-Layer Architecture

1. **Layer 1 — Shared Platform Foundation (`engine/qcore-base`, `logging`, `diagnostics`, `security`, `storage`, `ipc`, `json`, `host`):** Errors/Results, logging, crash recovery, DPAPI/SQLite storage, IPC, worker management, updates, and licensing.
2. **Layer 2 — Domain Engines (`engine/qcore-*`):** Format and media engines (`image`, `color`, `text`, `fonts`, `audio`, `video`, `media`, `project`, `doc`, `interchange`, `render`, `vector`, `metadata`) plus planned engines (`codec`, `pdf`, `layout`, `raw`, `assets`, `animation`, `automation`, `sync`). `gpu` exists as the L5 backend contract (`qcore-gpu`, QCORE_LAYERS), and the L4 hosts — `qcore-host`, `qcore-plugin`, `qcore-livelink` — sit with the hosts, not here; `qcore-app` is the suite app registry. Domain engines never depend on product-specific logic or UI.
3. **Layer 3 — Product Engines (`products/<app>-engine/`):** Product-specific domain logic (e.g., `photodraft-engine`, `vectordraft-engine`, `filmcraft-engine`, `effectdraft-engine`, `audiodraft-engine`) consuming `engine/qcore-*` contracts.
4. **Layer 4 — Shared UI System (`ui/design-system/`, `ui/shared-panels/`, `ui/shared-icons/`):** Unified workspace shell, dockable panels, dark/light themes, keyboard shortcut maps, and properties inspectors modeled on modern desktop design systems (Spectrum-class consistency without copying Adobe visuals).
5. **Layer 5 — Standalone Applications (`apps/<app>/`) & Suite Manager (`apps/qassimz-draft/`):** Each user-facing app has its own executable, App ID, `app.manifest.json`, isolated data/settings directories, native project extension, worker profile, and test suite. `qassimz-draft` manages installation, updates, versions, licensing, fonts, plugins, and recent projects.

## Core Ecosystem Pillars (Adobe-Class Integration)

- **QASSIMZ Live Link (Dynamic Link equivalent):** Cross-app live composition/asset linking over `qcore-ipc` so FilmCraft, EffectDraft, AudioDraft, PhotoDraft, VectorDraft, and PageDraft share live assets without intermediate exports.
- **QASSIMZ Libraries (`qcore-assets`):** Shared swatches, text styles, components, brushes, LUTs, and linked graphics updated across all applications ("edit once, update everywhere").
- **Unified Extensibility Platform (`qcore-plugin` — UXP-class):** Sandboxed manifest-driven plugins supporting both **Commands** (one-shot menu actions) and **Panels** (dockable workspace UI) plus hybrid C++ native plugins, governed by explicit filesystem/network/host permissions.
- **Unified Color & Font Services:** Suite-wide ICC/OCIO color pipeline (`qcore-color`) and instant font activation (`fontdraft` + `qcore-fonts`).

## Repository & CI Guardrails

- No app directory may be registered in CMake/CI without a passing smoke/unit test (exploratory code stays in `experiments/`).
- No edits to `engine/` without updating `docs/ENGINE_CHANGE_REGISTER.md`.
- No compiler/static-analysis suppressions (`NOLINT`, `/wd`, `DISABLED_`, `GTEST_SKIP`, `#if 0`).
- Closed dependency set: any new third-party library requires written owner approval and license/security review.
- `main` is protected; all changes land via Pull Request after 18/18 CI checks pass and explicit owner approval.
