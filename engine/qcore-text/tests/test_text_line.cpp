// qcore-text line tests (ORDER 68 Stage A).
#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/text/errors.hpp"
#include "qcore/text/line.hpp"

namespace {

using qcore::text::glyph;
using qcore::text::height_26_6;
using qcore::text::line;
using qcore::text::make_line;
using qcore::text::shaped_run;
using qcore::text::width_26_6;

shaped_run run_with_advance(std::int32_t advance_26_6) {
  shaped_run run;
  glyph entry;
  entry.x_advance_26_6 = advance_26_6;
  run.glyphs.push_back(entry);
  return run;
}

}  // namespace

TEST(TextLine, WidthSumsRunWidths) {
  std::vector<shaped_run> runs;
  runs.push_back(run_with_advance(256));
  runs.push_back(run_with_advance(512));
  const auto built = make_line(runs, 768, 192, 128);
  ASSERT_TRUE(built.has_value());
  EXPECT_EQ(width_26_6(built.value()), 768);
}

TEST(TextLine, HeightSumsTheMetrics) {
  const auto built = make_line({}, 768, 192, 128);
  ASSERT_TRUE(built.has_value());
  // 768 + 192 + 128 = 1088.
  EXPECT_EQ(height_26_6(built.value()), 1088);
}

TEST(TextLine, NegativeMetricIsACallerMistake) {
  const auto built = make_line({}, -1, 0, 0);
  ASSERT_FALSE(built.has_value());
  EXPECT_EQ(built.error().code, qcore::errors::kInvalidArgument);
  EXPECT_EQ(built.error().category, qcore::text::errors::kCategory);
}

TEST(TextLine, OverflowingHeightIsRefusedNotWrapped) {
  const auto built =
      make_line({}, std::numeric_limits<std::int32_t>::max(), 1, 0);
  ASSERT_FALSE(built.has_value());
  EXPECT_EQ(built.error().code, qcore::text::errors::kTextMetricOverflow);
}
