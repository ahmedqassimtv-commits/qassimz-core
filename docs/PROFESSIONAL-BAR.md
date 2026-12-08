# Professional Colour & Interchange Bar (`qcore-color` & `qcore-interchange`)

This document states the exact colour-science equations, control ranges,
reference white conventions, and honest scope boundaries implemented in
`engine/qcore-color` and `engine/qcore-interchange`. Every formula is tagged
either with its published standard source or explicitly labelled as **our
choice**.

---

## 1. Colour Pipeline (`engine/qcore-color`)

### Working Space & Transfer Functions

* **Working buffer:** Unclamped scene-linear IEEE-754 `float32` RGBA (`linear_image`). No clamping is performed between grading stages; values above `1.0` (specular highlights / HDR headroom) and below `0.0` (out-of-gamut excursion) are preserved until the final display/output transform.
* **Diffuse reference white (ITU-R BT.2408-7):** `1.0` linear = **203 cd/m²** (`kReferenceWhiteNits = 203.0`).
* **Rec.709 / sRGB OETF & EOTF (IEC 61966-2-1 / ITU-R BT.709):** Piecewise linear near black (`<= 0.0031308` encode / `<= 0.04045` decode, slope `12.92`), power curve `1.055 * x^(1/2.4) - 0.055` above.
* **Rec.2100 PQ (SMPTE ST 2084 / ITU-R BT.2100):** Exact ST 2084 constants (`m1 = 2610/16384`, `m2 = 2523/4096 * 128`, `c1 = 3424/4096`, `c2 = 2413/4096 * 32`, `c3 = 2392/4096 * 32`), scaled to `10,000 cd/m²` peak with `1.0` linear = `203 cd/m²`.
* **Rec.2100 HLG (ITU-R BT.2100):** Exact HLG OETF (`a = 0.17883277`, `b = 0.28466892`, `c = 0.55991073`), scene-referred with `1.0` linear mapped at `kReferenceWhiteNits`.
* **Chromatic Adaptation (Bradford, Lindbloom / CIE):** Exact 3x3 Bradford cone-response matrix (`M_BFD` and `M_BFD^-1`) transforming D65 ↔ target Kelvin/tint white point via Planckian locus approximation + Bradford diagonal scaling in cone space.

### Control Ranges & Equations (Single Source of Truth: `effect_defs()`)

All 11 controls are declared once in `engine/qcore-color/src/preset.cpp` (`effect_defs()`). Preset validation, serialization, and evaluation read from that table.

| # | Control ID | Parameters & Ranges | Mathematical Basis & Source |
| - | --- | --- | --- |
| 1 | `exposure` | `stops` in `[-5.0, +5.0]` (default `0.0`) | `rgb *= 2^stops` in scene-linear light (photographic stops, standard). |
| 2 | `contrast` | `amount` in `[-100.0, +100.0]` (default `0.0`), `pivot` in `[0.01, 1.0]` (default `0.18`) | Pivot-anchored power curve around `pivot` in scene-linear light (**our choice**: 18% middle grey default pivot). |
| 3 | `tone_range` | `highlights`, `shadows`, `whites`, `blacks` in `[-100.0, +100.0]` (default `0.0`) | Smooth luminance-weighted highlight/shadow/white/black roll-off preserving bright-edge detail without hard clipping (**our choice**). |
| 4 | `white_balance` | `temperature` in `[-100.0, +100.0]` (default `0.0`), `tint` in `[-100.0, +100.0]` (default `0.0`) | Bradford 3x3 chromatic adaptation along the CIE daylight locus to D65 (Bradford standard; slider-to-Kelvin/tint mapping is **our choice**). |
| 5 | `colour_intensity` | `saturation` in `[0.0, 200.0]` (default `100.0`), `vibrance` in `[-100.0, +100.0]` (default `0.0`) | Linear Rec.709 luminance `Y = 0.2126R + 0.7152G + 0.0722B` (ITU-R BT.709); vibrance weights low-chroma pixels with skin-tone protection (**our choice**). |
| 6 | `curves` | Control-point splines for master/R/G/B | Monotonic piecewise spline evaluated in perceptual domain with unclamped linear extension (**our choice**). |
| 7 | `wheels` | `lift_{r,g,b}` in `[-1.0, 1.0]`, `gamma_{r,g,b}` in `[0.2, 3.0]`, `gain_{r,g,b}` in `[0.0, 4.0]` | ASC CDL-style Slope/Offset/Power (`gain` = slope, `lift` = offset, `gamma` = inverse power) in linear light (ASC CDL v1.2). |
| 8 | `hsl_qualifier` | `hue_center` `[0, 360]`, `hue_width` `[1, 180]`, `sat_min/max` `[0, 1]`, `luma_min/max` `[0, 1]`, `softness` `[0, 1]`, `hue_shift` `[-180, 180]`, `sat_scale` `[0, 2]`, `luma_shift` `[-1, 1]` | Smoothstep cylindrical HSL matte modifying hue, saturation, and luminance (**our choice**). |
| 9 | `vignette` | `amount` `[-5.0, 5.0]`, `midpoint` `[0, 100]`, `roundness` `[-100, 100]`, `feather` `[0, 100]` | Elliptical radial falloff in normalized `[0,1]^2` frame coordinates (**our choice**). |
| 10 | `grain` | `amount` `[0, 100]`, `size` `[0.5, 4.0]`, `seed` `[0, 1000000]` | Deterministic hash-based zero-mean noise weighted by midtone bell curve (**our choice**). |
| 11 | `sharpen` | `amount` `[0, 100]`, `radius` `[0.5, 3.0]` | Luminance-weighted unsharp mask in linear light (**our choice**). |

### Still-Image Encoders (`qcore::color::encode_output`)

* `png16` (16-bit/channel PNG via `qcore-image`)
* `png8` (8-bit/channel PNG via `qcore-image`)
* `tiff16` (16-bit/channel TIFF via `qcore-image`)
* `psd16` (16-bit/channel PSD via `qcore-image`)
* `psd32f` (32-bit float PSD via `qcore-image`)
* `jpeg8` (8-bit JPEG via `qcore-image`)

---

## 2. Timeline Interchange (`engine/qcore-interchange`)

* **Timebase:** `kTicksPerSecond = 254,016,000,000` (exact integer ticks; divisible by 24, 25, 30, 48, 50, 60, 23.976 (`24000/1001`), 29.97 (`30000/1001`), 59.94 (`60000/1001`), and 44.1/48/96 kHz audio). Zero floating-point time values in the model.
* **Explicit loss reporting:** Every reader returns a `timeline_project` containing `import_report` (`understood_count` + `dropped` findings with `kind`, `location`, and `detail`). Nothing is silently dropped.
* **Untrusted input caps:** Bounded XML DOM (`kMaxXmlNodes = 250,000`, `kMaxXmlDepth = 64`, `kMaxXmlStringBytes = 4 MiB`), `.prproj` gzip cap (`kMaxPrprojUncompressedBytes = 64 MiB`) with mandatory CRC-32 and ISIZE verification before XML parsing, and strict refusal of unsupported newer schema versions (`fcproj > 1`, `prproj > 3`).

---

## 3. Explicitly Deferred Scope (Honest Boundaries)

The following items from the broader roadmap are **intentionally deferred** and not implemented in this branch:

1. **GPU compute backend (Stage 8, `wgpu-native` / Dawn):** `vcpkg.json` currently pins no GPU backend library, and this Linux CI/dev environment has no GPU adapter or MSVC toolchain. All grading runs on the deterministic CPU float32 reference evaluator.
2. **High-bit-depth video delivery codecs (10-bit 4:2:2 ProRes / DNxHR / H.265 / AV1):** No video muxer/codec dependency is added to `vcpkg.json` in this PR. Still-image delivery (`png16`, `png8`, `tiff16`, `psd16`, `psd32f`, `jpeg8`) is fully implemented and verified end-to-end.
3. **Premiere Pro parity:** `.prproj` support is strictly read-only and makes no Premiere Pro parity claim. Unsupported object classes and opaque base64 blobs are reported in `import_report::dropped`.
