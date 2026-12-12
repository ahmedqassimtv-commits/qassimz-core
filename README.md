# QASSIMZ Core & QASSIMZ Draft Suite

**Version:** `0.3.0` (`main`) · **Language:** Native C++20 · **Platform:** Windows (Win32 + WebView2) & Linux (headless engine CI) · **Build:** CMake + Ninja + vcpkg · **CI:** 18 required checks (test counts are pinned in `.github/scripts/expected_counts.json`)

**QASSIMZ Core** is a hardened, native C++20 desktop platform and shared media engine powering **QASSIMZ Draft** — a modular suite of standalone creative applications modeled on the workflow architecture of Adobe Creative Cloud (independent specialized apps, shared runtime & IPC worker, Live Link, shared libraries, unified plugin model, and suite manager).

---

## Architecture & How the Suite Works

```mermaid
flowchart TB
    subgraph L5["Layer 5: Standalone Applications (apps/)"]
        Hub["QASSIMZ Draft<br/>(Suite Manager)"]
        W1["Wave 1: PhotoDraft · VectorDraft · FontDraft"]
        W2["Wave 2: FilmCraft · AudioDraft · MediaDraft · AssetDraft"]
        W3["Wave 3: EffectDraft · LightDraft"]
        W4["Wave 4: PageDraft · DocDraft · UIDraft"]
    end

    subgraph L4["Layer 4: Shared UI & Desktop Host"]
        UI["Shared Design System & Panels (WebView2 Locked Origin)"]
        Host["qcore-host / qassimz-host<br/>(Win32 Shell + 64 KiB Strict JSON Bridge)"]
    end

    subgraph L3["Layer 3: Isolated Execution & Product Engines"]
        Prod["Product Engines (products/*-engine)<br/>Tools, Workspaces, Commands, Live Link"]
        Worker["qassimz-ipc-worker<br/>(Job Object Limit=1 · Per-Run 32B Token · Authenticode/SHA-256 Pin)"]
    end

    subgraph L2["Layer 2: Domain Engines (engine/qcore-* — Band 04–05)"]
        Img["Imaging & Color:<br/>qcore-image · qcore-color · qcore-doc"]
        Txt["Text & Fonts:<br/>qcore-text · qcore-fonts"]
        Med["Media & Projects:<br/>qcore-media · qcore-audio · qcore-video · qcore-project · qcore-interchange"]
        Ext["Extensibility:<br/>qcore-plugin (UXP-class Commands/Panels + Native SDK)"]
        Plan["Planned Domain Engines:<br/>qcore-codec · qcore-pdf · qcore-layout · qcore-raw · qcore-assets · qcore-animation"]
    end

    subgraph L1["Layer 1: Core Platform & Security (engine/qcore-* — Band 00–03)"]
        IPC["Band 03: qcore-ipc (Named Pipes · PID/SID Check)"]
        Sec["Band 02: qcore-security (Ed25519 · DPAPI · WinVerifyTrust) · qcore-storage (SQLite WAL · Atomic Save · Recovery Journal)"]
        Diag["Band 01: qcore-logging · qcore-json · qcore-diagnostics"]
        Base["Band 00: qcore-base"]
    end

    Hub --> Host
    W1 --> Host
    W2 --> Host
    W3 --> Host
    W4 --> Host
    Host <--> UI
    Host <--> Prod
    Host <--> IPC
    IPC <--> Worker
    Prod --> Img & Txt & Med & Ext
    Worker --> Img & Txt & Med & Plan
    Img & Txt & Med & Ext --> Sec & Diag & Base
```

> The band-to-layer mapping in this diagram is a summary. `docs/QCORE_LAYERS.md` is authoritative for layer assignment.

### Execution Flow (End-to-End)
1. **Launch & Isolation:** Each standalone app boots with its own App ID, manifest (`config/apps.manifest.json`), isolated settings/data paths, and hardened Win32 + WebView2 host (`https://app.qassimz.local`, strict 64 KiB JSON bridge).
2. **Untrusted I/O in Worker:** Opening or decoding any external file (PSD, TIFF, PDF, media containers) is dispatched over `qcore-ipc` (Named Pipe with PID/SID validation and constant-time 32-byte session token) to `qassimz-ipc-worker` running inside a 1-process Job Object.
3. **Domain & Product Processing:** Domain engines (`engine/qcore-*`) provide library-independent C++20 contracts; product engines (`products/*-engine`) manage tools, layers, timelines, and `qcore-doc` Undo/Redo commands.
4. **Durable Persistence & Recovery:** Saves use atomic replacement, single-instance locking, `.bak` settings backups, crash recovery journals, and SQLite in `WAL` + `synchronous=FULL` mode.
5. **Cross-App Integration:** Designed for **QASSIMZ Live Link** (Dynamic Link equivalent over `qcore-ipc`), **QASSIMZ Libraries** (`qcore-assets`), unified color (`qcore-color`), and suite-wide font activation (`fontdraft`).

---

## Suite Applications (`config/apps.manifest.json`)

| Application | Adobe Equivalent | Domain | Wave | Current Maturity |
|---|---|---|---|---|
| **QASSIMZ Draft** (`qassimz-draft`) | Creative Cloud Desktop | Launcher, updates, licensing, fonts, plugins, assets | Wave 0 | L0 (Planned) |
| **PhotoDraft** (`photodraft`) | Adobe Photoshop | Raster imaging, layers, masks, retouching | Wave 1 | L0 (Planned) |
| **VectorDraft** (`vectordraft`) | Adobe Illustrator | Vector paths, artboards, typography, SVG/PDF | Wave 1 | L0 (Planned) |
| **FontDraft** (`fontdraft`) | Adobe Fonts | Local font indexing, preview, variable axes, activation | Wave 1 | **L1 (Active on `main`)** |
| **MediaDraft** (`mediadraft`) | Adobe Media Encoder | Background encoding queue, presets, watch folders | Wave 2 | L0 (Planned) |
| **AssetDraft** (`assetdraft`) | Adobe Bridge | Universal asset browser, XMP metadata, review | Wave 2 | L0 (Planned) |
| **FilmCraft** (`filmcraft`) | Adobe Premiere Pro | Non-linear video editing (NLE), timeline, export | Wave 2 | L0 (Planned) |
| **AudioDraft** (`audiodraft`) | Adobe Audition | Waveform & multitrack audio editing, DSP, mixing | Wave 2 | L0 (Planned) |
| **EffectDraft** (`effectdraft`) | Adobe After Effects | Motion graphics, VFX compositing, keyframes | Wave 3 | L0 (Planned) |
| **LightDraft** (`lightdraft`) | Adobe Lightroom Classic | Photo catalog, RAW development, non-destructive grading | Wave 3 | L0 (Planned) |
| **PageDraft** (`pagedraft`) | Adobe InDesign | Multi-page layout, publishing, print PDF | Wave 4 | L0 (Planned) |
| **DocDraft** (`docdraft`) | Adobe Acrobat Pro | PDF creation, editing, forms, redaction, signing | Wave 4 | L0 (Planned) |
| **UIDraft** (`uidraft`) | Adobe XD | UI/UX components, auto-layout, prototyping | Wave 4 | L0 (Planned) |

Internal platform binaries (not user-facing products): `apps/qassimz-host`, `apps/qassimz-ipc-worker`, `apps/qassimz-smoke`, `apps/webview-smoke`.

---

## Engine Module Map (`engine/` — 26 Static Libraries)

| Band | Modules | Role |
|---|---|---|
| **Band 00** | `qcore-base` | Core primitives, results/errors, memory & string utilities |
| **Band 01** | `qcore-logging`, `qcore-json`, `qcore-diagnostics` | Structured logging, strict JSON parsing, crash & health diagnostics |
| **Band 02** | `qcore-security`, `qcore-storage` | Ed25519 verification (`libsodium`), DPAPI, rollback guard, `WinVerifyTrust`, SQLite WAL, atomic storage, SHA-256 cache |
| **Band 03** | `qcore-ipc` | Hardened Named Pipe IPC, framing, PID/SID checks, session token auth |
| **Band 04** | `qcore-image`, `qcore-color`, `qcore-doc`, `qcore-text`, `qcore-fonts`, `qcore-media`, `qcore-audio`, `qcore-video`, `qcore-project`, `qcore-interchange`, `qcore-render`, `qcore-metadata`, `qcore-vector`, `qcore-livelink`, `qcore-gpu` | 10 format readers (PNG, JPEG, PSD/PSB, TIFF, OpenRaster, Paint.NET, Krita, XCF, SVG, PDF), 7 pixel formats, ICC v2/v4, Undo/Redo command stack, media/timeline/project contracts |
| **Unassigned** | `qcore-app` | Suite app registry (manifest validation, per-app paths). Its layer is **unassigned pending the owner decision** — see `docs/QCORE_LAYERS.md` §6; this table does not decide it. |
| **Band 05** | `qcore-host`, `qcore-plugin` | Win32/WebView2 host shell runtime, sandboxed plugin host & contracts |
| **Band 06** | `apps/*` | `fontdraft`, `qassimz-host`, `qassimz-ipc-worker`, `qassimz-smoke`, `webview-smoke` |

Additional repository directories: `packages/qassimz_qdt` (Python QDT container reference + 14 adversarial test fixtures), `docs/` (API docs, `ENGINE_CHANGE_REGISTER.md`, `THREAT_MODEL.md`, `CI_GUARDRAILS.md`, `docs/products/`, `docs/architecture/`), `config/`, `schemas/`, `experiments/`, and `tools/local_gate.py`.

---

## Security Architecture & Open Hardening Gates

### Enforced Today
- **Host Hardening:** Win32 DLL search-order hardening in `main`, CurrentUser-only DACL, locked WebView2 origin (`https://app.qassimz.local`), strict 64 KiB typed JSON bridge.
- **Process Isolation:** `qassimz-ipc-worker` runs inside a Job Object capped at 1 process, authenticated via per-run 32-byte session token (constant-time compare) and verified via SHA-256 or pinned Authenticode signer thumbprint.
- **Path & File Integrity:** Canonical path checks rejecting symlinks, junctions, reparse points, and `../` traversal; `SecureZeroMemory` for secrets; monotonic rollback counter; fail-closed zeroed production Ed25519 key until key ceremony.

### Active Security Gaps Tracked Before Production Release
- **`SEC-05` (`#33`, `#34`, `#35`):** Wire `verify_revocation_payload` into the runtime update flow, support runtime key rejection without a rebuild, and enforce the 30-day offline revocation-check cap (`fail-closed`).
- **`GAP-02` (`#72`):** Complete Windows Defender lock smoke validation.
- **Installer Requirement:** `qassimz-host` imports `WebView2Loader.dll` alongside the binary (`/DEPENDENTLOADFLAG:0xA00`), so production installers must deploy to a non-user-writable directory (e.g., `Program Files`).
- **Threat Model Boundary (A2):** Same-user malware cannot be stopped by `CurrentUser` DPAPI/DACLs (explicitly documented in `docs/THREAT_MODEL.md`).

---

## What Exists Today vs. Active Engineering Gaps

- **Implemented & Tested:** Hardened Win32/WebView2 host, isolated IPC worker, durable SQLite/atomic storage, security primitives, 10 image/document readers, ICC v2/v4 color parsing (CPU float32), `qcore-doc` Undo/Redo, `fontdraft` foundation, and 18-check cross-platform CI.
- **Not Yet Implemented (Next Milestones):** Real media codec decoders (an LGPL-only, dynamically linked FFmpeg behind `qcore-codec`, owner decision 2026-12-12 in [`docs/adr/ADR-001-codec-boundary.md`](docs/adr/ADR-001-codec-boundary.md); the dependency links today and the decode surface is the next item), playback clock/loop, WASAPI audio output, executable timeline & GPU execution (`qcore-gpu`), video muxing/export, native document save, updater service, and CMake `install()`/`export()` packaging.

---

## Build, Tests & CI

### Building from a fresh clone

vcpkg is a Git submodule pinned to the `builtin-baseline` in `vcpkg.json`; a plain `git clone` leaves `third_party/vcpkg` empty and the configure step fails. The commands CI runs on Linux:

```bash
git clone --recurse-submodules https://github.com/ahmedqassimtv-commits/qassimz-core
cd qassimz-core            # already cloned without submodules? run: git submodule update --init third_party/vcpkg
./third_party/vcpkg/bootstrap-vcpkg.sh -disableMetrics
cmake --preset linux-gcc-debug
cmake --build --preset linux-gcc-debug
ctest --preset linux-gcc-debug --output-on-failure
```

On Windows use `third_party/vcpkg/bootstrap-vcpkg.bat` and one of the `windows-msvc-*` presets. The first configure downloads and builds every vcpkg dependency (gtest, libsodium, sqlite3, zlib 1.4, WebView2 on Windows), so it needs network access and takes a while.

Configure and build using CMake presets (`CMakePresets.json`) with Ninja and vcpkg:
- **Windows:** `windows-msvc-debug`, `windows-msvc-release`, `windows-msvc-asan`, `windows-msvc-release-cxx23`, `windows-msvc-analyze`, `windows-msvc-clang-tidy`, `windows-msvc-release-prod`
- **Linux:** `linux-gcc-debug`, `linux-gcc-asan`

Test counts are pinned in `.github/scripts/expected_counts.json` — that file, together with `docs/ENGINE_CHANGE_REGISTER.md`, is the authority for the current numbers (Linux and Windows totals, the `windows-msvc-asan` total, and the portable-suite list), enforced across **17 CI jobs + `engine-register`**. The numbers are not restated here: they move with almost every merge, and a second copy in prose is a copy that drifts.

---

## Rules That Govern a Change

1. **No push, tag, release, or merge without explicit owner approval:** A green CI run is permission to request approval, not permission to merge.
2. **Tests accompany every change:** There is no "tests later" phase. Exploratory code lives in `experiments/` and is never moved into protected trees without tests.
3. **Win32 code is unverified until Windows CI runs it:** Local Linux builds do not compile `_win32.cpp`; every PR must explicitly state Win32 path coverage.
4. **The dependency set is closed:** Only `zlib` is currently grandfathered. Any additional third-party library requires written owner approval, license review, supply-chain assessment, and update policy before a PR.
5. **No suppressions:** `/wd`, `#pragma warning(disable)`, `NOLINT`, `GTEST_SKIP`, `DISABLED_`, and `#if 0` are forbidden and fail CI if increased above baseline.
6. **Push once:** Newer pushes cancel in-flight CI runs; always report the run tied to the final branch head.
7. **Update `docs/ENGINE_CHANGE_REGISTER.md`** whenever any path under `engine/` is modified.

---

## Licence

`qassimz-core` is proprietary. `LICENSE` at the repository root is the
authority: **all rights reserved**, and no licence is granted for use, copying
or distribution of this code. The repository is public while the engine is
being built, which grants nothing beyond reading it. Third-party components
keep their own licences, recorded in [`docs/LICENCE-NOTES.md`](docs/LICENCE-NOTES.md).
