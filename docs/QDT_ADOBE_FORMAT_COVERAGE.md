# Adobe & Raster/Vector Format Coverage Study (ORDER 54, Stage 3, PR 8)

> [!IMPORTANT]
> **Gate status (ORDER 54 Rule 167):** Owner acceptance of this table — including every row marked `never` — is **OWED**. No Stage 3 PR 9 code (identifier layer, carry round-trip proof, or PNG read/write with pinned `zlib`) may start until the owner explicitly accepts this table.

## 1. Normative Coverage Table (Rule 128, Rule 133, Rule 135, Rule 156, Rule 159)

Only five support words exist across every app and UI string: **`carry`**, **`identify`**, **`preview`**, **`open`**, **`edit`**. No app may claim support above its row, and no badge or UI copy may say `"supports PSD"` or imply more than the row (Rules 128–129).

**Effort tiers (Rule 135):**
- `days`: 0–5 working days
- `weeks`: 1–8 weeks
- `months`: 2–6+ months
- `never`: not worth attempting at all (carry + identify only)

| Format | Hub | Raster / Image App | Vector / Layout App | Spec Citation & Date | Tier (Full Open/Edit) | Python Cost (v1 Scope) | C++ Engine Cost (v1 Scope) | Existing Library Option & Cost (Owner Decision, Not Taken Here) | Reverse-Engineering & Legal Notes (Recorded, Not Decided) |
|---|---|---|---|---|---|---|---|---|---|
| **PNG** | `carry`, `identify`, `preview` | `carry`, `identify`, `preview`, `open`, `edit` | `carry`, `identify`, `preview` | W3C PNG (Third Edition), 2025-06-24 / ISO/IEC 15948:2004 | `days` (read/write on approved `zlib`) | 2–4 working days (`zlib` stdlib) | 2–4 working days (pinned `zlib` via `vcpkg.json`, approved 2026-12-07) | `zlib` (approved 2026-12-07 17:25, zlib licence); `libpng` not requested | Open W3C/ISO standard; no reverse engineering. |
| **JPEG (JFIF/Exif)** | `carry`, `identify` | `carry`, `identify` | `carry`, `identify` | ITU-T T.81 / ISO/IEC 10918-1 (1992-09); JFIF 1.02 (1992-09) | `weeks` (from scratch) | 0.5 day (identify only in v1) | 0.5 day (identify only in v1) | `libjpeg-turbo` (BSD-3/IJG, 1–2 weeks integration + fuzzing) | Open ITU/ISO standard; no reverse engineering. |
| **TIFF** | `carry`, `identify` | `carry`, `identify` | `carry`, `identify` | Adobe TIFF 6.0 Specification (1992-06-03) | `weeks`–`months` (full tag/compression matrix) | 0.5 day (identify only in v1) | 0.5 day (identify only in v1) | `libtiff` (libtiff licence, 2–3 weeks integration + security hardening) | Public spec; large attack surface in full decoders. |
| **PSD** | `carry`, `identify` | `carry`, `identify` | `carry`, `identify` | Adobe Photoshop File Formats Specification (2019-11; partial, omits newer layer effects) | `never` (full edit); `months` (partial flat/layer read) | 0.5 day (identify only in v1) | 0.5 day (identify only in v1) | No complete permissive C++ writer; `psd-tools` (MIT, Python-only, read-focused) | Partially documented; proprietary adjustment/smart-object descriptors couple tightly to Photoshop versions. Legal/interop posture recorded for owner, not decided here. |
| **PSB** | `carry`, `identify` | `carry`, `identify` | `carry`, `identify` | Adobe Photoshop Large Document Format (same 2019-11 partial spec, 64-bit offsets) | `never` (full edit); `months` (partial read) | 0.5 day (identify only in v1) | 0.5 day (identify only in v1) | Same as PSD | Same version-coupling & partial-spec limits as PSD. |
| **AI (Adobe Illustrator)** | `carry`, `identify` | `carry`, `identify` | `carry`, `identify` | `undocumented` (modern `.ai` is PDF 1.4+ wrapper + proprietary private PGF stream; legacy `.ai` is PostScript) | `never` (native `.ai` edit) | 0.5 day (identify only in v1) | 0.5 day (identify only in v1) | PDF compatibility stream readable only via a PDF engine (`pdfium`/`poppler`, `months` + licence review) | Private PGF data is undocumented and version-coupled to Illustrator releases; legal/clean-room posture recorded for owner, not decided here. |
| **PDF** | `carry`, `identify` | `carry`, `identify` | `carry`, `identify` | ISO 32000-2:2020 (PDF 2.0, 2020-12) | `months` (full reader); `weeks` (minimal PDF writer — **named future candidate**) | 0.5 day (identify only in v1); 2–4 weeks for later minimal writer | 0.5 day (identify only in v1); 2–4 weeks for later minimal writer | `PDFium` (Apache-2.0/BSD, heavy build + security maintenance) or `MuPDF` (AGPL/commercial) | Open ISO standard; minimal PDF export writer is a clean future candidate (no reverse engineering). |
| **INDD (InDesign)** | `carry`, `identify` | `carry`, `identify` | `carry`, `identify` | `undocumented` (proprietary binary database format) | `never` | 0.5 day (identify only in v1) | 0.5 day (identify only in v1) | None (no reliable open-source writer/editor) | Completely undocumented binary format coupled to every InDesign release; legal/reverse-engineering risk recorded for owner, not decided here. |
| **IDML (InDesign Markup)** | `carry`, `identify` | `carry`, `identify` | `carry`, `identify` | Adobe IDML File Format Specification (CS6 / 2012-05; ZIP + XML package) | `weeks`–`months` (**named future candidate** for structured import/export) | 0.5 day (identify only in v1); 3–6 weeks for later structured reader | 0.5 day (identify only in v1); 4–8 weeks for later C++ reader | Standard ZIP + XML (`zlib` approved + XML parser decision needed later) | Documented XML-in-ZIP interchange format; viable future candidate without touching `.indd`. |
| **SVG** | `carry`, `identify` | `carry`, `identify` | `carry`, `identify` | W3C SVG 1.1 Second Edition (2011-08-16) / SVG 2 Candidate Rec (2018-10-04) | `months` (full CSS/DOM/filter renderer) | 0.5 day (identify only in v1) | 0.5 day (identify only in v1) | `resvg` (MPL-2.0, Rust) or `ThorVG` (MIT, C++, 2–4 weeks integration) | Open W3C standard; full rendering has large CSS/text/filter complexity. |
| **EPS** | `carry`, `identify` | `carry`, `identify` | `carry`, `identify` | Adobe EPSF 3.0 Specification (1992-05-01; PostScript Level 2/3) | `never` (PostScript interpreter is a Turing-complete security risk) | 0.5 day (identify only in v1) | 0.5 day (identify only in v1) | `Ghostscript` (AGPL/commercial — incompatible with permissive closed/commercial shipping without licence) | Legacy Turing-complete PostScript format; deprecated even by Adobe. |
| **Camera RAW (DNG / CR2 / NEF / ARW)** | `carry`, `identify` | `carry`, `identify` | `carry`, `identify` | DNG 1.7.1.0 (Adobe, 2023-09); CR2/NEF/ARW `undocumented` (TIFF-based vendor MakerNotes) | `never` (from scratch); `weeks` with library | 0.5 day (identify only in v1) | 0.5 day (identify only in v1) | `LibRaw` (LGPL-2.1/CDDL, 2–3 weeks integration + licence review) | DNG is documented; vendor RAW MakerNotes are undocumented and camera-model-coupled. Legal/interop posture recorded for owner, not decided here. |

## 2. The Blocking Primitive (`inflate` / `zlib` — Rule 66 & Rule 17)
- `inflate` (RFC 1950 / RFC 1951) is the single blocking primitive shared by PNG, ZIP-compressed PSD channels, IDML packages, and FlateDecode PDF streams.
- **Decision settled (2026-12-07 17:25):** The owner explicitly approved **`zlib`** as the single permitted third-party dependency exception for ORDER 54, pinned to an exact version in `vcpkg.json` with its zlib licence recorded in PR 9. Python already includes `zlib` in its standard library.
- Because `zlib` is approved, **PNG read and write stay in scope for PR 9** (not deferred). No other third-party dependency is added or approved here.

## 3. Expected Outcome & Dual-Implementation Cost Confirmation (Rule 67)
This study **confirms** ORDER 54's expected outcome (Rules 149–150) with no material divergence:
- **`carry`** for every format (byte-identical SHA-256 round-trip inside `.Qdt`, including every `never` row).
- **`identify`** for every format (single bounded module `packages/qassimz_qdt/identify.py`, <= 64 KiB read, <= 50 ms, magic-bytes only, never trusts file extension, returns `unknown` instead of throwing).
- **PNG `preview`, `open`, `edit` (read and write)** in PR 9 on top of approved `zlib`.
- **JPEG, TIFF, PSD, PSB, AI, PDF, INDD, IDML, SVG, EPS, Camera RAW:** `carry` + `identify` only in v1.
- **Only two candidates named for later real work:** **IDML** (XML-in-ZIP interchange) and a **minimal PDF writer** (export only).
- **Estimated v1 cost (matches Rule 150's 5–9 working days):**
  - Coverage study & table (this PR 8): 2–3 days (complete).
  - Identifier layer (`identify.py` + real-file corpus + carry proof): 3–5 working days (Python) + 3–5 working days if mirrored in C++ later.
  - PNG read/write on pinned `zlib`: 2–4 working days (Python) + 2–4 working days (C++ engine).

## 4. What Remains Owed Before PR 9 (Rule 68 / Rule 167)
- **Owner acceptance of Section 1's table** (including all `never` rows and the five-word UI vocabulary) is **owed**. PR 9 will not start until the owner explicitly accepts this table.
