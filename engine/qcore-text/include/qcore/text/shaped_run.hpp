// qcore::text::shaped_run and shape() — a run of glyphs and the Stage A
// shaping contract (ORDER 68 Stage A).
//
// Stage A shapes nothing. shape() exists so the contract is fixed before the
// engine arrives: an empty string shapes to an empty run, never an error,
// because empty text is a normal state for a text field and not a failure.
// Non-empty input is judged in order — style first, then UTF-8 well-formedness
// — and then refused with kTextShapingUnavailable, because Stage B is where
// the approved FreeType and HarfBuzz dependencies land. No path in this
// module opens a font or produces a glyph.
#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

#include "qcore/result.hpp"
#include "qcore/text/glyph.hpp"
#include "qcore/text/style.hpp"

namespace qcore::text {

// Glyphs shaped under one style in one direction. A plain value: copying it
// copies the glyph numbers and the style snapshot, and shares nothing with
// the original. The style is carried by value so a run stays interpretable
// after the caller has moved on to another style.
struct shaped_run {
  std::vector<glyph> glyphs;
  direction run_direction = direction::automatic;
  style run_style;

  bool operator==(const shaped_run& other) const = default;
};

// The run's horizontal advance in 26.6 fixed point, summed wide so a long
// run cannot wrap the total. Offsets move a glyph, not the pen, so they do
// not count toward the width.
std::int64_t width_26_6(const shaped_run& run);

// Shape `text` under `run_style`. Empty text returns an empty run carrying
// the style snapshot and its direction. A style validate_style() refuses is
// kTextInvalidStyle; bytes that are not well-formed UTF-8 are
// kTextInvalidUtf8; any other non-empty input is kTextShapingUnavailable
// until Stage B.
result<shaped_run> shape(std::string_view text, const style& run_style);

}  // namespace qcore::text
