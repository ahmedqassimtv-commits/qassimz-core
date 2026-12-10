// qcore-text glyph tests (ORDER 68 Stage A). A glyph is numbers only, so
// copying one can never share pixel storage with the original.
#include <gtest/gtest.h>

#include "qcore/text/glyph.hpp"

namespace {

using qcore::text::glyph;

glyph sample_glyph() {
  glyph value;
  value.glyph_id = 42;
  value.cluster = 3;
  value.x_advance_26_6 = 512;
  value.y_advance_26_6 = 0;
  value.x_offset_26_6 = -64;
  value.y_offset_26_6 = 128;
  return value;
}

}  // namespace

TEST(TextGlyph, DefaultIsTheMissingGlyph) {
  const glyph value;
  EXPECT_EQ(value.glyph_id, 0U);
  EXPECT_EQ(value.cluster, 0U);
  EXPECT_EQ(value.x_advance_26_6, 0);
  EXPECT_EQ(value.y_advance_26_6, 0);
  EXPECT_EQ(value.x_offset_26_6, 0);
  EXPECT_EQ(value.y_offset_26_6, 0);
}

TEST(TextGlyph, EqualityIsByValue) {
  EXPECT_EQ(sample_glyph(), sample_glyph());
  glyph changed = sample_glyph();
  changed.x_offset_26_6 = 0;
  EXPECT_NE(sample_glyph(), changed);
}

TEST(TextGlyph, CopyIsIndependentOfTheOriginal) {
  glyph original = sample_glyph();
  glyph copy = original;
  copy.glyph_id = 7;
  copy.x_advance_26_6 = 0;
  EXPECT_EQ(original.glyph_id, 42U);
  EXPECT_EQ(original.x_advance_26_6, 512);
  EXPECT_NE(original, copy);
}
