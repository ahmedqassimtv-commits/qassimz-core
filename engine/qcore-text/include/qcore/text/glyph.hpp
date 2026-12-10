// qcore::text::glyph — one shaped glyph as a value (ORDER 68 Stage A).
//
// A glyph here is numbers, never pixels: an id into a face the caller does
// not hold yet, the cluster it came from, and its advance and offset in 26.6
// fixed point. Rasterising a glyph into an image is a later stage's work and
// a different module's type; nothing in this struct can own a pixel, which
// is what makes copying a run cheap and safe.
#pragma once

#include <cstdint>

namespace qcore::text {

struct glyph {
  // The face's glyph index. 0 is .notdef in every OpenType face, and the
  // default here, so a default glyph is the missing-glyph box rather than a
  // plausible letter.
  std::uint32_t glyph_id = 0;
  // The byte offset in the source text of the first code point this glyph
  // came from. Clusters are how a caret finds its way back to the text.
  std::uint32_t cluster = 0;
  std::int32_t x_advance_26_6 = 0;
  std::int32_t y_advance_26_6 = 0;
  std::int32_t x_offset_26_6 = 0;
  std::int32_t y_offset_26_6 = 0;

  bool operator==(const glyph& other) const = default;
};

}  // namespace qcore::text
