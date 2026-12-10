// qcore::text::errors — the text engine's error codes (block 13001-13099,
// category "qcore.text"). Pure C++20 public header: no platform header, no
// font library, no shaping engine.
//
// A code is allocated once and never renumbered; match on category and code
// together. The block is declared in the table in docs/ENGINE_API.md section 2
// and in the manifest of .github/scripts/check_error_code_blocks.py, which is
// what makes it a partition rather than a claim. The neighbouring blocks are
// taken: 11001-11099 is qcore-fonts and 12001-12099 is qcore-audio, so text
// starts at 13001 rather than sharing either.
#pragma once

namespace qcore::text::errors {

// The category string every qcore::text error carries.
inline constexpr const char* kCategory = "qcore.text";

// A style whose numbers do not describe a usable face request: a size that
// is not positive or past the engine cap, a weight outside 100-900, or an
// empty family or language name.
inline constexpr int kTextInvalidStyle = 13001;

// Input bytes that are not well-formed UTF-8: a stray continuation byte, an
// overlong encoding, a surrogate half, or a code point past U+10FFFF. The
// engine takes UTF-8 only, so this is refused before any shaping is tried.
inline constexpr int kTextInvalidUtf8 = 13002;

// Text in a script the shaping stage does not handle yet. Reserved for the
// stage that shapes for real; Stage A never returns it, because Stage A
// refuses every non-empty input with kTextShapingUnavailable first.
inline constexpr int kTextUnsupportedScript = 13003;

// A style feature the shaping stage does not implement (a variation axis, an
// OpenType feature tag the engine does not honour). Reserved like
// kTextUnsupportedScript: Stage A does not reach it.
inline constexpr int kTextUnsupportedFeature = 13004;

// Shaping was asked for before the shaping stage exists. Stage A carries the
// value types and the empty-input contract only: no font is opened and no
// glyph is produced, so every non-empty input ends here until Stage B lands
// the approved FreeType and HarfBuzz dependencies.
inline constexpr int kTextShapingUnavailable = 13005;

// The shaping engine ran and failed on input it accepts in principle. A
// Stage B code: Stage A has no engine to fail.
inline constexpr int kTextShapingFailed = 13006;

// Line metrics whose ascent, descent and leading do not fit the fixed-point
// range a line carries. The sum is computed wide and refused rather than
// wrapped, because a wrapped height lays text out on top of itself.
inline constexpr int kTextMetricOverflow = 13007;

// An internal invariant broke. No Stage A path returns it; it exists so a
// later stage never has to borrow another module's number for "this cannot
// happen".
inline constexpr int kTextInternal = 13008;

}  // namespace qcore::text::errors
