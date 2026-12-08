# `engine/qcore-color`

Deterministic linear-light float32 colour grading, versioned preset schema, 12-look catalogue, and still-image output encoding for `qassimz-core` (ORDER 64 Stages 4–7).

## Working Spaces & Convention

- **Rec.709** (`rec709`): ITU-R BT.709 OETF/EOTF and primaries.
- **Rec.2100 PQ** (`rec2100_pq`): SMPTE ST 2084 with reference white `1.0 = 203 cd/m²` (ITU-R BT.2408).
- **Rec.2100 HLG** (`rec2100_hlg`): ARIB STD-B67 / BT.2100 with `1.0 = 203 cd/m²` (75% HLG reference white).
- All effect evaluation runs in linear light (`float`), with **no inter-stage clamping**.

## Design Attribution

The effects-are-data architecture (one `effect_defs()` definition table driving both validation and evaluation) and the `1.0 = 203 cd/m²` linear HDR convention were informed by studying `github.com/storytold/filmcraft`. All C++20 code here is written from scratch for `qassimz-core`; no ArtCraft branding or Premiere assets are included. See `docs/LICENCE-NOTES.md` and `docs/PROFESSIONAL-BAR.md`.
