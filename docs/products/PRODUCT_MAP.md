# QASSIMZ Suite Product Map

QASSIMZ Draft is a suite of standalone creative applications built on top of the shared **QASSIMZ Core** (`engine/qcore-*`) platform, modeled on the modular architecture of Adobe Creative Cloud.

## Core User-Facing Applications

| App ID | Product Name | Adobe Equivalent | Primary Domain | Wave |
|---|---|---|---|---|
| `qassimz-draft` | QASSIMZ Draft | Creative Cloud Desktop | Suite launcher, installer, updates, account, licensing, fonts, plugins, assets | Wave 0 |
| `photodraft` | PhotoDraft | Adobe Photoshop | Raster imaging, layers, masks, retouching, compositing | Wave 1 |
| `vectordraft` | VectorDraft | Adobe Illustrator | Vector illustration, paths, typography, logos, SVG/PDF | Wave 1 |
| `fontdraft` | FontDraft | Adobe Fonts / Manager | Font indexing, preview, variable axes, activation across suite | Wave 1 |
| `mediadraft` | MediaDraft | Adobe Media Encoder | Background encoding queue, transcoding presets, watch folders | Wave 2 |
| `assetdraft` | AssetDraft | Adobe Bridge | Universal asset browser, XMP metadata, contact sheets, review | Wave 2 |
| `filmcraft` | FilmCraft | Adobe Premiere Pro | Non-linear video editing (NLE), timeline, tracks, export | Wave 2 |
| `audiodraft` | AudioDraft | Adobe Audition | Waveform & multitrack audio editing, mixing, restoration | Wave 2 |
| `effectdraft` | EffectDraft | Adobe After Effects | Motion graphics, VFX compositing, keyframe animation | Wave 3 |
| `lightdraft` | LightDraft | Adobe Lightroom Classic | Photo catalog, RAW development, non-destructive color grading | Wave 3 |
| `pagedraft` | PageDraft | Adobe InDesign | Multi-page layout, publishing, typography, print PDF | Wave 4 |
| `docdraft` | DocDraft | Adobe Acrobat Pro | PDF creation, editing, forms, redaction, signing, security | Wave 4 |
| `uidraft` | UIDraft | Adobe XD (Figma-class) | UI/UX design, components, auto-layout, interactive prototyping | Wave 4 |

## Architectural Decision: MediaDraft vs. AssetDraft

Following Adobe's separation of **Media Encoder** and **Bridge**, `mediadraft` is dedicated strictly to background encoding/render queues and watch folders, while `assetdraft` serves as the suite-wide visual asset and metadata browser.

## Internal Platform Components (Not User Products)

- `apps/qassimz-host`: Shared desktop host shell (Win32 + WebView2) transitioning into a shared runtime via `engine/qcore-host`.
- `apps/qassimz-ipc-worker`: Isolated out-of-process worker for heavy/untrusted I/O, decoding, and rendering.
- `apps/qassimz-smoke` and `apps/webview-smoke`: Internal QA and CI smoke harnesses.

## Deferred Wave 5 Expansion Candidates

To be scoped only after Waves 0–4 reach production maturity (L3+):
`animatedraft` (Animate), `characterdraft` (Character Animator), `drawdraft` (Fresco), `copydraft` (InCopy), `webdraft` (Dreamweaver), `expressdraft` (Express), `aidraft` (Firefly), `modeldraft` / `materialdraft` / `paint3ddraft` / `stagedraft` (Substance 3D).
