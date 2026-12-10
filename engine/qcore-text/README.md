# qcore-text

The text engine's types: a style, a glyph, a shaped run and a line, plus the
Stage A shaping contract. Layer L3 (docs/QCORE_LAYERS.md). It depends on
`qcore-base` and `qcore-image` headers only.

## Stage A scope

This stage is values and one contract, deliberately:

- `errors.hpp` — error block 13001–13099, category `qcore.text`, eight codes
  (13001–13008). The neighbouring blocks are taken (11001–11099 is
  `qcore-fonts`, 12001–12099 is `qcore-audio`), so text starts at 13001.
- `style.hpp` — the face request: family, size in 26.6 fixed point, weight,
  italic, direction, language. The default family is IBM Plex Sans Arabic
  (owner decision D5), also the corpus face. `validate_style()` is the one
  place a style is judged.
- `glyph.hpp` — one glyph as numbers: face glyph id, source cluster, advance
  and offset in 26.6 fixed point. A glyph owns no pixels; rasterising is a
  later stage.
- `shaped_run.hpp` — glyphs shaped under one style in one direction, the
  run's width, and `shape()`.
- `line.hpp` — runs plus shared vertical metrics, with `make_line()` judging
  the metrics before the width and height sums are trusted.

`shape()` in Stage A: an empty string shapes to an empty run, never an error.
Non-empty input is checked in order — style, then UTF-8 well-formedness — and
refused with `kTextShapingUnavailable`. No font is opened and no glyph is
produced; the refusal is the honest Stage A behaviour, not a placeholder
success.

## Owner decisions (ORDER 68, D1–D6, answered "as written")

- FreeType (FTL) and HarfBuzz (MIT) are approved as two new dependencies,
  statically linked — Stage B, not this stage. Nothing here links either.
- No ICU. Bidi is implemented in-house from the Unicode algorithm in a later
  stage.
- Greedy line breaking for v1.
- IBM Plex Sans Arabic is the default and corpus face.
- The Unicode version is whatever is current when Stage D starts, recorded
  then with its SHA-256.

## Tests

26 cases in six suites (`TextErrors`, `TextStyle`, `TextGlyph`,
`TextShapedRun`, `TextLine`, `TextShape`), all portable. They pin the Stage A
contract: every error code distinct and inside 13001–13099, glyph and
shaped_run comparing and copying by value without owning pixels, and an empty
string shaping to an empty run rather than an error.
