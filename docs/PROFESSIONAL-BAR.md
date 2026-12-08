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
* **Rec.709 OETF and its inverse (ITU-R BT.709):** the curve actually implemented in `engine/qcore-color/src/colour_space.cpp` (`linear_to_encoded` and `encoded_to_linear`) is the BT.709 one: `4.5 * L` below `L = 0.018` and `1.099 * L^0.45 - 0.099` above, with the inverse switching at `E = 0.081` and evaluating `((E + 0.099) / 1.099)^(1/0.45)`. This is **not** the sRGB curve. The sRGB piecewise constants (`0.0031308`, `12.92`, `1.055`, `2.4`) are not used in this module; the sRGB transfer function lives in `engine/qcore-image/src/colour.cpp:77-87`, and `colour_profile::srgb()` in `engine/qcore-image/include/qcore/image/colour.hpp:106` is the sRGB primaries and white point, not a curve.
* **Rec.2100 PQ (SMPTE ST 2084 / ITU-R BT.2100):** Exact ST 2084 constants (`m1 = 2610/16384`, `m2 = 2523/4096 * 128`, `c1 = 3424/4096`, `c2 = 2413/4096 * 32`, `c3 = 2392/4096 * 32`), scaled to `10,000 cd/m²` peak with `1.0` linear = `203 cd/m²`.
* **Rec.2100 HLG (ITU-R BT.2100):** Exact HLG OETF (`a = 0.17883277`, `b = 0.28466892`, `c = 0.55991073`), scene-referred with `1.0` linear mapped at `kReferenceWhiteNits`.
* **Chromatic Adaptation (Bradford, Lindbloom / CIE):** exact 3x3 Bradford cone-response matrix (`M_BFD` and `M_BFD^-1`) transforming D65 to a target white point. The target is computed from the CIE **daylight locus** (`daylight_locus_xy`, the CIE 15:2004 cubic fit, clamped to 2500 K to 25000 K), not from the Planckian locus, plus a tint offset applied to the y chromaticity, then Bradford diagonal scaling in cone space. The slider to mired mapping is our choice and is documented in the `white_balance` row below.

### Control Ranges & Equations (Single Source of Truth: `effect_defs()`)

All 11 controls are declared once in `engine/qcore-color/src/preset.cpp` (`effect_defs()`). Preset validation, serialization, and evaluation read from that table.

| # | Control ID | Parameters & Ranges | Mathematical Basis & Source |
| - | --- | --- | --- |
| 1 | `exposure` | `stops` in `[-5.0, +5.0]` (default `0.0`) | `rgb *= 2^stops` in scene-linear light (photographic stops, standard). |
| 2 | `contrast` | `amount` in `[-100.0, +100.0]` (default `0.0`), `pivot` in `[0.01, 1.0]` (default `0.18`) | Pivot-anchored power curve around `pivot` in scene-linear light (**our choice**: 18% middle grey default pivot). |
| 3 | `tone_range` | `highlights`, `shadows`, `whites`, `blacks` in `[-100.0, +100.0]` (default `0.0`) | Smooth luminance-weighted highlight/shadow/white/black roll-off preserving bright-edge detail without hard clipping (**our choice**). |
| 4 | `white_balance` | `temperature` in `[-100.0, +100.0]` (default `0.0`), `tint` in `[-100.0, +100.0]` (default `0.0`) | Bradford 3x3 chromatic adaptation along the CIE daylight locus to D65 (Bradford standard; slider-to-Kelvin/tint mapping is **our choice**). |
| 5 | `colour_intensity` | `saturation` in `[0.0, 200.0]` (default `100.0`), `vibrance` in `[-100.0, +100.0]` (default `0.0`) | Luminance `Y` from `linear_luma` in the working space, Rec.709 coefficients `0.21263901`, `0.71516868`, `0.07219232` (ITU-R BT.709; the previous text rounded them to `0.2126`, `0.7152`, `0.0722`). Each channel becomes `Y + (channel - Y) * total_sat` with `total_sat = max(saturation * (1 + vibrance * (1 - current_sat)), 0)` and `current_sat = (max - min) / max` in linear light, so a muted colour moves further than a saturated one. **There is no skin-tone protection:** `apply_colour_intensity` has no hue-dependent weighting, and this document does not claim any (**our choice**). |
| 6 | `curves` | Control-point splines for master/R/G/B | Monotonic piecewise spline evaluated in perceptual domain with unclamped linear extension (**our choice**). |
| 7 | `wheels` | `lift_{r,g,b}` in `[-1.0, 1.0]`, `gamma_{r,g,b}` in `[0.2, 3.0]`, `gain_{r,g,b}` in `[0.0, 4.0]` | ASC CDL-style Slope/Offset/Power (`gain` = slope, `lift` = offset, `gamma` = inverse power) in linear light (ASC CDL v1.2). |
| 8 | `hsl_qualifier` | `hue_center` `[0, 360]`, `hue_width` `[1, 180]`, `sat_min/max` `[0, 1]`, `luma_min/max` `[0, 1]`, `softness` `[0, 1]`, `hue_shift` `[-180, 180]`, `sat_scale` `[0, 2]`, `luma_shift` `[-1, 1]` | Smoothstep cylindrical HSL matte modifying hue, saturation, and luminance (**our choice**). |
| 9 | `vignette` | `amount` `[-5.0, 5.0]`, `midpoint` `[0, 100]`, `roundness` `[-100, 100]`, `feather` `[0, 100]` | Elliptical radial falloff in normalized `[0,1]^2` frame coordinates (**our choice**). |
| 10 | `grain` | `amount` `[0, 100]`, `size` `[0.5, 4.0]`, `seed` `[0, 1000000]` | Deterministic hash-based zero-mean noise weighted by midtone bell curve (**our choice**). |
| 11 | `sharpen` | `amount` `[0, 100]`, `radius` `[0.5, 3.0]` | Per-channel unsharp mask in linear light with a fixed 3x3 kernel `[1 2 1; 2 4 2; 1 2 1] / 16`: `out = in + 1.25 * (amount / 100) * (in - blur)`, edge clamped, not luminance weighted. `radius` is declared and validated but does not change the kernel, because the kernel is fixed; that gap is recorded here rather than hidden (**our choice**). |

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
3. **Premiere Pro `.prproj`:** **read and write both exist.** `read_prproj` verifies the gzip CRC-32 and the ISIZE field before parsing, caps the uncompressed payload at 64 MiB, and refuses `PremiereData Version > 3`. `write_prproj` produces a gzip stream, either as an edited round trip that preserves unknown classes and opaque base64 blobs verbatim or as a fresh project.
   **Opening a written file in Premiere Pro is NOT verified.** No run on this repository has opened a `.prproj` produced by `write_prproj` in Premiere, and nothing here records such a result. The written path is unverified: the round-trip tests prove that our reader accepts what our writer emits, which is a different claim from Premiere accepting it. Until a written file is opened in Premiere and the outcome recorded in this document, treat the writer as unproven for interoperability.
   No Premiere Pro parity claim is made. Unsupported object classes and opaque base64 blobs are reported in `import_report::dropped`.
