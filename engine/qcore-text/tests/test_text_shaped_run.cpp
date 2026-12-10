// qcore-text shaped_run tests (ORDER 68 Stage A).
#include <gtest/gtest.h>

#include "qcore/text/shaped_run.hpp"

namespace {

using qcore::text::direction;
using qcore::text::glyph;
using qcore::text::shaped_run;
using qcore::text::width_26_6;

shaped_run sample_run() {
  shaped_run run;
  run.run_direction = direction::right_to_left;
  glyph first;
  first.glyph_id = 10;
  first.x_advance_26_6 = 320;
  first.x_offset_26_6 = 64;
  glyph second;
  second.glyph_id = 11;
  second.cluster = 2;
  second.x_advance_26_6 = 448;
  run.glyphs.push_back(first);
  run.glyphs.push_back(second);
  return run;
}

}  // namespace

TEST(TextShapedRun, EmptyRunHasZeroWidth) {
  const shaped_run run;
  EXPECT_TRUE(run.glyphs.empty());
  EXPECT_EQ(width_26_6(run), 0);
}

TEST(TextShapedRun, WidthSumsAdvancesNotOffsets) {
  // 320 + 448 = 768. The first glyph's 64-unit offset moves the glyph, not
  // the pen, so it is not part of the width.
  EXPECT_EQ(width_26_6(sample_run()), 768);
}

TEST(TextShapedRun, EqualityIsByValue) {
  EXPECT_EQ(sample_run(), sample_run());
  shaped_run changed = sample_run();
  changed.run_direction = direction::left_to_right;
  EXPECT_NE(sample_run(), changed);
}

TEST(TextShapedRun, CopyIsIndependentOfTheOriginal) {
  shaped_run original = sample_run();
  shaped_run copy = original;
  copy.glyphs.clear();
  copy.run_style.weight = 700;
  EXPECT_EQ(original.glyphs.size(), 2U);
  EXPECT_EQ(original.run_style.weight, 400);
  EXPECT_NE(original, copy);
}
