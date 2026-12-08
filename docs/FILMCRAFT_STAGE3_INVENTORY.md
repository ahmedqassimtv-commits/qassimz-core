# ORDER 64 — Stage 3: `engine/qcore-filmcraft` Inventory Gate

- **Base commit:** `a0aed7b` (`origin/main`, merge of PR #90)
- **Date:** 2026-12-08
- **Stage 3 status:** **Gate document only (no code).** Answers below identify **three direct contradictions** between the current tree and ORDER 64 Part 3 (§3.2, §3.3, and "What is not in this order") that require explicit owner decisions before Stage 4 begins.

---

## 1. What `engine/qcore-image` decodes and encodes today

| Format | Decode / Import | Encode / Export | Files | Notes |
|---|---|---|---|---|
| **PNG** | Yes (8/16-bit, alpha, Adam7 interlaced) | Yes (8/16-bit via pinned `zlib` 1.4) | `engine/qcore-image/include/qcore/image/png.hpp`, `engine/qcore-image/src/png.cpp` | Lossless |
| **JPEG** | Yes (baseline & progressive, 8-bit, Exif/ICC preserved) | Yes (baseline 8-bit; unmodified save pass-through) | `engine/qcore-image/include/qcore/image/jpeg.hpp`, `engine/qcore-image/src/jpeg.cpp` | Lossy 8-bit |
| **PSD / PSB** | Yes (8/16-bit int, 32-bit float; RGB/Grayscale/CMYK/Lab; Phases A–C; 64-bit PSB) | Yes (layered + merged composite, verbatim preserved blocks) | `engine/qcore-image/include/qcore/image/psd.hpp`, `engine/qcore-image/src/psd.cpp` | Lossless |
| **TIFF** | Yes (baseline stripped/tiled + Photoshop layered tag `37724`) | Yes (baseline + Photoshop layered tag `37724`) | `engine/qcore-image/include/qcore/image/tiff.hpp`, `engine/qcore-image/src/tiff.cpp` | Lossless |
| **OpenRaster (`.ora`)** | Yes | Yes | `engine/qcore-image/include/qcore/image/ora_pdn.hpp`, `engine/qcore-image/src/ora_pdn.cpp` | Lossless (round-trip proven; no external fixture) |
| **Paint.NET (`.pdn`)** | Yes | Yes | `engine/qcore-image/include/qcore/image/ora_pdn.hpp`, `engine/qcore-image/src/ora_pdn.cpp` | Lossless (round-trip proven; no external fixture) |
| **Krita (`.kra`)** | Yes | Yes | `engine/qcore-image/include/qcore/image/kra_xcf.hpp`, `engine/qcore-image/src/kra_xcf.cpp` | Lossless (round-trip proven; no external fixture) |
| **GIMP XCF (`.xcf`)** | Yes (v000–v023, 64-bit pointers, RLE/zlib tiles) | Yes | `engine/qcore-image/include/qcore/image/kra_xcf.hpp`, `engine/qcore-image/src/kra_xcf.cpp` | Lossless |
| **SVG** | Import only (shapes/paths/curves; always `read_only = true`) | No | `engine/qcore-image/include/qcore/image/svg.hpp`, `engine/qcore-image/src/svg.cpp` | Read-only import |
| **PDF** | Structural import (Flate streams; no font rendering / placed images) | Minimal PDF 1.4 export writer | `engine/qcore-image/include/qcore/image/pdf.hpp`, `engine/qcore-image/src/pdf.cpp` | Structural |
| **EPS, AI, INDD, Camera RAW** | Identify & carry only (`<= 64 KiB` magic bytes; returns `kRecognisedNotRendered`) | Preserve verbatim only | `engine/qcore-image/include/qcore/image/identify.hpp`, `engine/qcore-image/src/identify.cpp` | Permanently `never` |
| **Video / intermediate / delivery codecs** | **None** | **None** | — | No 10-bit 4:2:2 intermediate, no high-bit-depth delivery video codec anywhere in the tree |

---

## 2. Pixel buffer, channel layout, bit depth, and colour handling

- **Owning pixel buffer (`engine/qcore-image/include/qcore/image/pixel.hpp`, `engine/qcore-image/src/pixel.cpp`):**
  - Closed v1 set of **7 formats** (`pixel_format` at `pixel.hpp:50`):
    - `rgba8_unorm_premul`, `rgba8_unorm_straight` (4 ch, uint8)
    - `rgba16_unorm_premul`, `rgba16_unorm_straight` (4 ch, uint16)
    - `rgba32_float_premul` (4 ch, float32)
    - `gray8_unorm`, `gray16_unorm` (1 ch, uint8/uint16)
  - Canonical working format: `kWorkingFormat = pixel_format::rgba16_unorm_premul` (`pixel.hpp:82`); display format: `kDisplayFormat = pixel_format::rgba8_unorm_premul` (`pixel.hpp:84`).
  - Tightly packed rows (`stride_bytes = width * bytes_per_pixel`), checked arithmetic on construction, explicit `convert()` with optional 4x4 Bayer ordered dithering on 8-bit reduction.
  - **Clamping note:** `convert()` clamps float channels to `[0, 1]` when converting out of float (`pixel.hpp:21-22`).
- **Layered document model (`engine/qcore-image/include/qcore/image/document.hpp`, `engine/qcore-image/src/document.cpp`):**
  - `image_document` carries `color_mode` (`rgb`, `grayscale`, `cmyk`, `lab`), `bit_depth` (`bits8`, `bits16`, `bits32`), `icc_profile`, `exif_data`, `original_bytes`, `layers` (each with `std::vector<std::uint8_t> pixels`, `channel_count`, `mask`, `text`, `adjustment`, `effects`, `children`, `preserved_blocks`), and `read_only` / `read_only_warning`.
  - Note: `image_document` stores raw byte vectors per layer and is not yet bridged directly to `pixel_buffer` / `profiled_image`.

---

## 3. Linear-light and colour-management code

- **Exists (`engine/qcore-image/include/qcore/image/colour.hpp`, `engine/qcore-image/src/colour.cpp`):**
  - Built-in sRGB matrix/TRC profile (`colour_profile::srgb()`, `colour.hpp:106`, IEC 61966-2-1 primaries, Bradford D65-to-D50 matrix, piecewise sRGB TRC).
  - Portable ICC v2/v4 matrix/TRC reader (`colour_profile::from_icc`, 4 MiB bound; refuses LUT-only profiles with `kImageProfileUnsupported`).
  - Transfer function kinds (`transfer_kind` at `colour.hpp:74`): `srgb`, `gamma`, `parametric` (ICC `para` types 0–4), `table` (ICC `curv`). `linearise()` / `encode()` preserve out-of-gamut values until final quantization.
  - Six-step `colour_transform` (`colour.hpp:214`): unpremultiply -> linearise -> composed 3x3 XYZ D50 matrix -> inverse TRC encode -> premultiply; identity path is bit-exact.
  - `profiled_image` (`colour.hpp:145`) couples `pixel_buffer`, `colour_profile`, and `profile_assumed_srgb`.
- **Does NOT exist yet:**
  - No Rec.709 transfer function preset, no Rec.2020 primaries, no Rec.2100 **PQ (ST 2084)** or **HLG** OETF/EOTF with the `1.0 = 203 cd/m²` convention (§3.2).
  - No exposed chromatic-adaptation (Bradford / CAT02) daylight-locus temperature/tint operator (§3.2).
  - No non-clamping f32 linear-light effect evaluation pipeline (can be built inside `engine/qcore-filmcraft` on top of `pixel_buffer::rgba32_float_premul` or a dedicated linear f32 buffer).

---

## 4. `third_party/` contents and licences

- **`engine/qcore-image/third_party/`** (the single permitted attribution location):
  - `LICENSE-APACHE`: Apache License 2.0 text (elected for the 6 ported modules from `github.com/storytold/photocraft` at `45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a`).
  - `NOTICE`: upstream notice file carried verbatim.
  - `ATTRIBUTION.md`: lists the 6 ported modules (`psd.cpp`, `tiff.cpp`, `ora_pdn.cpp`, `kra_xcf.cpp`, `svg.cpp`, `pdf.cpp`, Apache-2.0) and runtime dependency `zlib 1.4` (Zlib licence).
- **`third_party/` (repository root):**
  - `third_party/vcpkg`: Git submodule pinned to `ba33ef1a2fb3c6519e819cd767bb8fd1677f1323` (MIT).
- **`vcpkg.json` dependencies:**
  - `gtest` (tests only, BSD-3-Clause), `libsodium` (ISC), `sqlite3` (public domain / blessing), `webview2` (Windows only, Microsoft), `zlib` pinned to `1.4` (Zlib licence; linked statically on Windows via `cmake/vcpkg-triplets/x64-windows.cmake`).
  - **No `wgpu-native`, Dawn, or video codec library is present or approved in `vcpkg.json`.**

---

## 5. What `qcore-json` gives for schema validation

- Files: `engine/qcore-json/include/qcore/json/json.hpp`, `engine/qcore-json/src/json.cpp`.
- **Provides:** strict UTF-8 JSON parser and compact deterministic writer; rejects duplicate keys and trailing data; caps nesting depth at `kMaxJsonDepth = 32` (`json.hpp:23`); six value kinds (`null`, `boolean`, `number`, `string`, `object`, and `array` since REG-159, `json.hpp:30`).
- **Does NOT provide:**
  - **No JSON arrays by default:** the parser returns `bad_json("arrays are not supported")` unless the caller opts in. As of REG-159 (`2026-12-08`) `qcore-json` carries `value::kind::array` and `parse_options { bool allow_arrays = false; }`, so arrays are available to documents that enable them (colour presets, OTIO, `.fcproj`) while the bridge and settings contracts still reject them. This paragraph describes the tree at the time of the gate; see Revision 1 at the end of this document.
  - **No schema validator:** all schema/range validation is hand-written in C++ over `qcore::json::value`.

---

## 6. Which of the three layers the tree already makes possible — and contradictions with ORDER 64

| Layer | Status on current tree | Blocking contradictions |
|---|---|---|
| **Layer 1 — Preset (Stage 4)** | Partially possible | **Contradiction 2:** `qcore-json` rejects arrays (`json.cpp:214`). An ordered effect chain and curve point lists cannot be standard JSON arrays unless either (a) flat indexed keys (`effect.0.id`, `effect.0.exposure`, ...) are approved for the preset schema, or (b) `qcore-json` is extended with arrays. |
| **Layer 2 — Effects (Stage 5, CPU)** | Possible inside `engine/qcore-filmcraft` | No tree contradiction for CPU f32 linear-light evaluation. **Contradiction 3 (for Stage 8 GPU & reference pin):** `docs/QDT_ADOBE_FORMAT_COVERAGE.md:43` pins `storytold/filmcraft` at `01528aad734795d8a78eb8149d18fb7f6035d48e` (a newer commit `832a0be41c4c5fd919f9a2cbb3f21c34b1d19187` requires an explicit owner pin entry), and `vcpkg.json` has no `wgpu-native`/Dawn dependency (nor is a GPU present on this Linux CI/agent VM). |
| **Layer 3 — Encode (Stage 6)** | **Still-image lossless/8-bit JPEG only** | **Contradiction 1:** §3.2 ("Encode") requires *"at least one 10-bit 4:2:2 intermediate, one high-bit-depth delivery codec, and one lossless image sequence"*, whereas **"What is not in this order"** (ORDER 64 line 309) explicitly states *"Video, timelines, motion and audio inside the engine ... Everything in Part 3 is still-image work"*, and `engine/qcore-image` has no video codecs and no approved codec dependency beyond `zlib`. |

---

## Gate Verdict — Stopping at Stage 3 Boundary

Per ORDER 64 §3.3 Stage 0 (*"If the answers contradict this order, say so and stop"*) and the closing rule (*"stop at that stage boundary and report. Do not improvise quietly"*), Stage 4 does not start until the owner confirms:

1. **Preset schema encoding (Stage 4):** Use flat indexed keys in `qcore-json` (preserving `qcore-json`'s no-array invariant) **or** extend `qcore-json` to support arrays?
2. **Encode targets (Stage 6):** Scope Stage 6 to still/sequence targets already supported by `engine/qcore-image` (16-bit PNG sequence, 16/32-bit TIFF/PSD, 8-bit JPEG) and defer 10-bit 4:2:2 intermediate & high-bit-depth video delivery codecs to the future video/timeline order (matching line 309)?
3. **Upstream pin & Stage 8 GPU:** Record owner approval for `storytold/filmcraft` commit `832a0be41c4c5fd919f9a2cbb3f21c34b1d19187` (Apache-2.0) and confirm whether Stages 4–7 proceed CPU-only first (with Stage 8 GPU deferred until a GPU backend dependency is approved in `vcpkg.json`).

---

## Revision 1 (2026-12-08, after REG-159)

Section 5 and the Layer 1 row of section 6 record that `qcore-json` rejects arrays. That was true when
this gate was written and is no longer true. REG-159 added `value::kind::array` and
`parse_options { bool allow_arrays = false; }`, so the colour preset parser and the interchange readers
parse arrays with `allow_arrays = true`, while bridge v1 and the settings documents keep the loud
refusal. Decision 1 at the end of this document was therefore taken as "extend `qcore-json`", and the
work landed.

Decisions 2 and 3 are recorded as deferred scope in `docs/PROFESSIONAL-BAR.md` section 3: no GPU backend
and no video codec dependency is in `vcpkg.json`, and Stage 6 shipped still-image targets only. The
`.prproj` statement in that section has since been corrected: read and write both exist, and a written
file opening in Premiere Pro is not verified.
