# Adobe & Raster/Vector Format Coverage Study (ORDER 54, Stage 3, PR 8)

> [!NOTE]
> **Gate status (ORDER 54 Rule 167):** Owner acceptance was given on **2026-12-08** (recorded in Section 2.1 below and in `engine/qcore-image/third_party/ATTRIBUTION.md:3`). It covers the coverage table (Section 1), the `never` rows (EPS, AI, INDD, Camera RAW), the strict no-silent-loss rule (Section 3), and the porting posture and Apache-2.0 election (Section 2.1). It does **not** cover adopting an external binary corpus source (Section 4 remains an open question), adding any third-party dependency beyond pinned `zlib` (Section 5), or claiming support beyond `carry` + `identify` for any `never` format.

## 1. Normative Coverage Table (Rule 128, Rule 133, Rule 135, Rule 156, Rule 159)

Only five support words exist across every app and UI string: **`carry`**, **`identify`**, **`preview`**, **`open`**, **`edit`**. No app may claim support above its row, and no badge or UI copy may say `"supports PSD"` or imply more than the row (Rules 128–129). For **AI**, **INDD**, and **Camera RAW**, support is permanently **`carry`, `identify` only** — any claim of support in the UI or in any text is strictly forbidden.

**Effort tiers (Rule 135):**
- `days`: 0–5 working days
- `weeks`: 1–8 weeks
- `months`: 2–6+ months
- `never`: not worth attempting at all (carry + identify only)

| Format | Hub | Raster / Image App | Vector / Layout App | Spec Citation & Date | Tier (Full Open/Edit) | Python Cost (PR 9 Scope) | C++ Engine Cost (PR 9 / PR 10+ Scope) | Open-Source Reference / Library Posture (Owner Decision) | Reverse-Engineering & Legal Notes |
|---|---|---|---|---|---|---|---|---|---|
| **PNG** | `carry`, `identify`, `preview` | `carry`, `identify`, `preview`, `open`, `edit` *(PR 9)* | `carry`, `identify`, `preview` | W3C PNG (Third Edition), 2025-06-24 / ISO/IEC 15948:2004 | `days` (read/write on approved `zlib`) | 2–4 working days (`zlib` stdlib) | PR 9: 2–4 working days (pinned `zlib` via `vcpkg.json`, approved 2026-12-07) | `zlib` (approved 2026-12-07 17:25, zlib licence); `libpng` not requested | Open W3C/ISO standard; no reverse engineering. |
| **PSD** | `carry`, `identify` | PR 9: `carry`, `identify`; PR 10+: `carry`, `identify`, `preview`, `open`, `edit` *(layered read/write: 8/16/32-bit; RGB, Grayscale, CMYK, Lab)* | `carry`, `identify` | Adobe Photoshop File Formats Specification (2019-11; partial, omits newer layer effects) | `months` (staged Phases A → B → C in PR 10+ after document model exists) | PR 9: 0.5 day (identify only) | PR 9: 0.5 day (identify); PR 10+: `months` (Phases A → B → C) | **Owner-approved port/adaptation (2026-12-08)** from `github.com/storytold/photocraft` (`45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a`, `crates/io/src/psd_import*`, `psd_export*`, `blocks*`, `channel_map`, `adjust_map`, `effects_map`, `text_import`, Rust, Apache-2.0) into C++20/Python with `LICENSE-APACHE`, `NOTICE`, and `ATTRIBUTION.md`; no Rust dependency added | Partially documented; unrepresented blocks must be preserved byte-for-byte or opened read-only with visible warning (Section 3). |
| **PSB** | `carry`, `identify` | PR 9: `carry`, `identify`; PR 10+: `carry`, `identify`, `preview`, `open`, `edit` *(layered read/write: 8/16/32-bit; RGB, Grayscale, CMYK, Lab; 64-bit offsets)* | `carry`, `identify` | Adobe Photoshop Large Document Format (2019-11 partial spec, 64-bit length/offset variant of PSD) | `months` (shared architecture with PSD, PR 10+ after document model exists) | PR 9: 0.5 day (identify only) | PR 9: 0.5 day (identify); PR 10+: bundled with PSD Phases A → B → C | **Owner-approved port/adaptation (2026-12-08)** from `github.com/storytold/photocraft` (`45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a`, Apache-2.0) into C++20/Python with `LICENSE-APACHE`, `NOTICE`, and `ATTRIBUTION.md`; no Rust dependency added | Same strict byte-for-byte preservation / read-only warning rule as PSD (Section 3). |
| **TIFF (incl. Photoshop Layers)** | `carry`, `identify` | PR 9: `carry`, `identify`; PR 10+: `carry`, `identify`, `preview`, `open`, `edit` *(Photoshop layered TIFF read/write via Image Source Data tag `37724`)* | `carry`, `identify` | Adobe TIFF 6.0 Specification (1992-06-03) + Adobe Photoshop TIFF Technical Notes (2002-03-22) | `weeks`–`months` (layered TIFF read/write in PR 10+ alongside PSD/PSB) | PR 9: 0.5 day (identify only) | PR 9: 0.5 day (identify); PR 10+: `weeks`–`months` | **Owner-approved port/adaptation (2026-12-08)** from `github.com/storytold/photocraft` (`45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a`, `crates/io/src/tiff_layers.rs`, Apache-2.0) into C++20/Python with `LICENSE-APACHE`, `NOTICE`, and `ATTRIBUTION.md`; no `libtiff` or Rust dependency added | Public TIFF 6.0 spec + Photoshop layer-block embedding; strict unrepresented-block preservation rule applies (Section 3). |
| **OpenRaster (`.ora`)** | `carry`, `identify` | PR 9: `carry`, `identify`; Post-PSD/PSB: `carry`, `identify`, `preview`, `open`, `edit` | `carry`, `identify` | OpenRaster Specification 0.0.5 (Freedesktop / Create Project, ZIP + `stack.xml` + PNG layers) | `weeks` *(queued immediately after PSD/PSB/TIFF because format is simpler)* | PR 9: 0.5 day (identify only) | Post-PSD/PSB: 1–2 weeks (built on approved `zlib` + PNG) | **Owner-approved port/adaptation (2026-12-08)** from `github.com/storytold/photocraft` (`45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a`, `crates/io/src/ora*`, Apache-2.0) on top of approved `zlib` + internal PNG codec; attribution preserved | Open community specification; no reverse engineering. |
| **Paint.NET (`.pdn`)** | `carry`, `identify` | PR 9: `carry`, `identify`; Post-PSD/PSB: `carry`, `identify`, `preview`, `open`, `edit` | `carry`, `identify` | Community-documented `.pdn` container (header + XML metadata + gzip/compressed layer surfaces) | `weeks` *(queued immediately after PSD/PSB/TIFF alongside OpenRaster)* | PR 9: 0.5 day (identify only) | Post-PSD/PSB: 2–3 weeks | **Owner-approved port/adaptation (2026-12-08)** from `github.com/storytold/photocraft` (`45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a`, `crates/io/src/pdn*`, Apache-2.0) using approved `zlib`; attribution preserved | Unrepresented metadata/effects follow the strict preservation / read-only rule (Section 3). |
| **Krita (`.kra`)** | `carry`, `identify` | PR 9: `carry`, `identify`; Post-ORA/PDN: `carry`, `identify`, `preview`, `open`, `edit` | `carry`, `identify` | Krita `.kra` Format Documentation (KDE/Krita, ZIP + `maindoc.xml` + raw/compressed tile data) | `weeks`–`months` *(queued after OpenRaster & Paint.NET)* | PR 9: 0.5 day (identify only) | Post-ORA/PDN: `weeks`–`months` | **Owner-approved port/adaptation (2026-12-08)** from `github.com/storytold/photocraft` (`45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a`, `crates/io/src/kra*`, Apache-2.0) using approved `zlib`; no Krita/Qt dependency added | Openly documented format; strict preservation / read-only rule applies to unsupported node types (Section 3). |
| **GIMP XCF (`.xcf`)** | `carry`, `identify` | PR 9: `carry`, `identify`; Post-ORA/PDN: `carry`, `identify`, `preview`, `open`, `edit` | `carry`, `identify` | GIMP XCF Specification (GIMP `devel-docs/xcf.txt`, v0–v14) | `weeks`–`months` *(queued after OpenRaster & Paint.NET)* | PR 9: 0.5 day (identify only) | Post-ORA/PDN: `weeks`–`months` | **Owner-approved port/adaptation (2026-12-08)** from `github.com/storytold/photocraft` (`45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a`, `crates/io/src/xcf*`, Apache-2.0) into C++20/Python with attribution; no GPL/LGPL library linked | Publicly documented binary tile format; strict preservation / read-only rule applies (Section 3). |
| **JPEG (JFIF/Exif)** | `carry`, `identify` | `carry`, `identify` | `carry`, `identify` | ITU-T T.81 / ISO/IEC 10918-1 (1992-09); JFIF 1.02 (1992-09) | `weeks` (from scratch) | PR 9: 0.5 day (identify only) | PR 9: 0.5 day (identify only) | `libjpeg-turbo` (BSD-3/IJG, 1–2 weeks integration + fuzzing — not approved yet) | Open ITU/ISO standard; no reverse engineering. |
| **PDF** | `carry`, `identify` | `carry`, `identify` | `carry`, `identify` | ISO 32000-2:2020 (PDF 2.0, 2020-12) | `months` (full reader); `weeks` (minimal PDF writer — **future candidate**) | PR 9: 0.5 day (identify only) | PR 9: 0.5 day (identify only); 2–4 weeks for later minimal writer | `PDFium` (Apache-2.0/BSD) or `MuPDF` (AGPL/commercial) — not approved | Open ISO standard; minimal PDF export writer is a clean future candidate. |
| **IDML (InDesign Markup)** | `carry`, `identify` | `carry`, `identify` | `carry`, `identify` | Adobe IDML File Format Specification (CS6 / 2012-05; ZIP + XML package) | `weeks`–`months` (**future candidate** for structured import/export) | PR 9: 0.5 day (identify only) | PR 9: 0.5 day (identify only); 4–8 weeks for later C++ reader | Standard ZIP + XML (`zlib` approved; XML parser decision later) | Documented XML-in-ZIP interchange format; viable future candidate without touching `.indd`. |
| **SVG** | `carry`, `identify` | `carry`, `identify` | `carry`, `identify` | W3C SVG 1.1 Second Edition (2011-08-16) / SVG 2 Candidate Rec (2018-10-04) | `months` (full CSS/DOM/filter renderer) | PR 9: 0.5 day (identify only) | PR 9: 0.5 day (identify only) | `resvg` (MPL-2.0, Rust) or `ThorVG` (MIT, C++) — not approved | Open W3C standard; full rendering has large CSS/text/filter complexity. |
| **EPS** | `carry`, `identify` | `carry`, `identify` | `carry`, `identify` | Adobe EPSF 3.0 Specification (1992-05-01; PostScript Level 2/3) | `never` (PostScript interpreter is a Turing-complete security risk) | PR 9: 0.5 day (identify only) | PR 9: 0.5 day (identify only) | `Ghostscript` (AGPL/commercial — incompatible without licence) | Legacy Turing-complete PostScript format; deprecated even by Adobe. |
| **AI (Adobe Illustrator)** | `carry`, `identify` | `carry`, `identify` | `carry`, `identify` | `undocumented` (modern `.ai` is PDF 1.4+ wrapper + proprietary private PGF stream; legacy `.ai` is PostScript) | `never` (**identify-only; no support claim allowed in UI or text**) | PR 9: 0.5 day (identify only) | PR 9: 0.5 day (identify only) | None — permanently `carry` + `identify` only | Private PGF data is undocumented and version-coupled. **Any UI or text claim of `.ai` support is strictly forbidden.** |
| **INDD (InDesign)** | `carry`, `identify` | `carry`, `identify` | `carry`, `identify` | `undocumented` (proprietary binary database format) | `never` (**identify-only; no support claim allowed in UI or text**) | PR 9: 0.5 day (identify only) | PR 9: 0.5 day (identify only) | None — permanently `carry` + `identify` only | Completely undocumented proprietary binary format. **Any UI or text claim of `.indd` support is strictly forbidden.** |
| **Camera RAW (DNG / CR2 / NEF / ARW)** | `carry`, `identify` | `carry`, `identify` | `carry`, `identify` | DNG 1.7.1.0 (Adobe, 2023-09); CR2/NEF/ARW `undocumented` (TIFF-based vendor MakerNotes) | `never` (**identify-only; no support claim allowed in UI or text**) | PR 9: 0.5 day (identify only) | PR 9: 0.5 day (identify only) | None — permanently `carry` + `identify` only | Vendor RAW MakerNotes are undocumented and camera-coupled. **Any UI or text claim of RAW support is strictly forbidden.** |

## 2. Photoshop-Class Target, Open-Source Porting Posture & Phased Delivery

### 2.1 Target Formats & Owner-Approved Porting Posture
- **Primary raster target (PR 10+):** Full Photoshop-class layered interchange:
  - **PSD & PSB** layered read and write across **8-bit, 16-bit, and 32-bit** per channel and **RGB, Grayscale, CMYK, and Lab** color modes.
  - **TIFF with Photoshop layers** read and write.
- **Porting sources approved by the owner on 2026-12-08:**
  1. **Raster / Layered Image Formats:** `https://github.com/storytold/photocraft` pinned at commit `45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a` (pure **Rust**, **Apache-2.0** elected) — `crates/io/src/` (`psd_import`, `psd_export`, `tiff_layers`, `ora`, `pdn`, `kra`, `xcf`, `blocks`, `channel_map`, `adjust_map`, `effects_map`, `text_import`).
  2. **Video / Media Containers & NLE Timeline Interchange:** `https://github.com/storytold/filmcraft` pinned at commit `01528aad734795d8a78eb8149d18fb7f6035d48e` (pure **Rust**, **Apache-2.0** elected) — `crates/isobmff` (MP4/MOV), `crates/matroska` (MKV/WebM), `crates/codecs` (`mp4`, `mkv`, `mxf`, `avi`, `mpeg`, `ogg`, `y4m`, `webm_alpha`), `crates/interchange` (`fcpxml`, `fcp7`, `otio`, `edl`, `aaf`, `omf`, `ale`), `crates/cfb`, `crates/captions`.
  - **Commit pinning rule:** Any future port from a newer upstream commit of either repository requires a new recorded entry naming that exact commit SHA.
  - **Licence election:** Every ported module elects **Apache-2.0 only**. The upstream MIT branch is not elected, so MIT licence text is not required.
  - **Porting posture:** Because both `photocraft` and `filmcraft` are written in Rust while `qassimz-core` is C++20 + Python, we **port and adapt** their format parsing/writing logic directly into our C++20/Python library without adding a Rust toolchain or external Rust crate dependency.
  - **Mandatory Apache-2.0 compliance:** Every ported/adapted module MUST preserve upstream copyright and attribution notices, every ported file MUST carry a clear modification notice, and the repository MUST ship `LICENSE-APACHE`, `NOTICE`, and `ATTRIBUTION.md`.
  - **In-file upstream notices:** Any copyright, licence, or attribution notice inside an upstream source file MUST be carried verbatim into the corresponding ported module.
  - **Trademark & branding rule:** Neither upstream project's name nor logo may appear in any UI, copy, titles, or file-type badges; attribution belongs strictly in repository licence/attribution files.
- **Delivery sequence:** See Section 6.
- **Permanently identify-only formats:** **AI**, **INDD**, and **Camera RAW (DNG/CR2/NEF/ARW)** remain `carry` + `identify` only. No UI badge, menu item, dialog, documentation, or marketing text may claim support for them.

### 2.2 Layer Feature Phases (PR 10+ — Starts Only After Engine Document Model Exists)
- **Phase A (Core Layered Raster):** Raster layers, layer groups (folder hierarchy), layer ordering, layer names, visibility (show/hide), opacity, core blend modes, and layer masks.
- **Phase B (Rich Non-Raster Layers):** Text layers and adjustment layers.
- **Phase C (Effects):** Layer effects (drop shadow, stroke, glow, bevel/emboss, overlays, etc.).

## 3. Strict Unrepresented-Data Preservation Rule (Normative — No Silent Loss)

> [!CAUTION]
> **No silent data loss, ever.** This rule is normative for every layered reader/writer (PSD, PSB, TIFF, `.ora`, `.pdn`, `.kra`, `.xcf`):
> 1. Any section, tagged block, descriptor, resource, or layer feature in a file that the engine cannot represent natively MUST be handled in one of only two ways:
>    - **Preserved verbatim byte-for-byte** inside the document structure and written back intact on save; **OR**
>    - The file MUST open **read-only with a visible warning** explaining what cannot be represented.
> 2. **Silently dropping, zeroing, or altering unrepresented data is strictly forbidden.**
> 3. Rewriting a file is **not** required to produce a byte-identical output file (e.g. header/offsets/compression layout may be re-serialized cleanly), **but it MUST preserve every unrepresented block/structure intact byte-for-byte**.

## 4. Real Photoshop Corpus & Round-Trip Verification (PR 10+)
Before any PSD/PSB phase is marked complete, a corpus of **real Photoshop-authored files** MUST pass automated open + round-trip verification covering:
- Raster layers and layer ordering
- Nested layer groups
- Layer masks
- Text layers
- Adjustment layers
- 16-bit and 32-bit channel depths
- CMYK color mode
- Large **PSB** document (64-bit offsets)
- Round-trip verification confirming all represented layers match and all unrepresented blocks are preserved verbatim without silent loss.

- **Corpus source (open question — not a binding requirement yet):** Candidate SHA-256 manifests exist at the pinned `photocraft` commit (`45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a`): `photoshop-corpus.sha256` (258 files) and `psd-corpus.sha256` (170 files), with the binary corpus files kept **outside this repository**. Whether this upstream corpus source is adopted remains an **open question** pending explicit owner approval of the corpus source.

## 5. The Blocking Primitive (`inflate` / `zlib` — Rule 66 & Rule 17)
- `inflate` (RFC 1950 / RFC 1951) is the single blocking primitive shared by PNG, ZIP-compressed PSD/PSB/TIFF channels, OpenRaster, Paint.NET, Krita, IDML, and FlateDecode PDF streams.
- **Decision settled (2026-12-07 17:25):** The owner explicitly approved **`zlib`** as the single permitted third-party dependency exception for ORDER 54, pinned to an exact version in `vcpkg.json` with its zlib licence recorded in PR 9. Python already includes `zlib` in its standard library.
- No other third-party dependency is added or approved here.

## 6. PR Boundary & Sequencing (PR 9 vs PR 10+)
1. **PR 9 (unchanged):**
   - Single bounded identifier module (`packages/qassimz_qdt/identify.py`, <= 64 KiB read, <= 50 ms, magic-bytes only, never trusts extension, returns `unknown` instead of throwing).
   - `carry` byte-identical SHA-256 round-trip proof across all formats (including `never` rows).
   - **PNG** read and write on approved pinned `zlib`.
2. **PR 10+ — Layered Photoshop Formats (starts ONLY after the engine document model exists):**
   - Layered **PSD**, **PSB**, and **Photoshop-layered TIFF** delivered in stages (Phases A → B → C).
3. **After PSD / PSB / TIFF:**
   - **OpenRaster (`.ora`)** and **Paint.NET (`.pdn`)**.
4. **After OpenRaster & Paint.NET:**
   - **Krita (`.kra`)** and **GIMP XCF (`.xcf`)**.
5. **Dedicated Video / Timeline PRs (starts ONLY after the engine timeline model exists):**
   - Video/audio containers and NLE timeline interchange formats ported from `filmcraft` in their own standalone PRs.

## 7. What Remains Owed Before PR 9 (Rule 68 / Rule 167)
- **Owner acceptance of Section 1's revised table and Section 3's preservation rule** is **owed**. PR 9 will not start until PR #84 is merged and the owner explicitly accepts this document.
