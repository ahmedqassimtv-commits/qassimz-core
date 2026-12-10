// qcore-text style tests (ORDER 68 Stage A).
#include <gtest/gtest.h>

#include "qcore/text/errors.hpp"
#include "qcore/text/style.hpp"

namespace {

using qcore::text::direction;
using qcore::text::style;
using qcore::text::validate_style;

}  // namespace

TEST(TextStyle, DefaultsNameTheCorpusFaceAt16Points) {
  const style value;
  EXPECT_EQ(value.font_family, "IBM Plex Sans Arabic");
  // 16 points at 64 units per point.
  EXPECT_EQ(value.size_26_6, 1024);
  EXPECT_EQ(value.weight, 400);
  EXPECT_FALSE(value.italic);
  EXPECT_EQ(value.run_direction, direction::automatic);
  EXPECT_EQ(value.language, "ar");
}

TEST(TextStyle, EqualityIsByValue) {
  style first;
  style second;
  EXPECT_EQ(first, second);
  second.weight = 700;
  EXPECT_NE(first, second);
}

TEST(TextStyle, ValidateAcceptsTheDefault) {
  EXPECT_TRUE(validate_style(style{}).has_value());
}

TEST(TextStyle, ValidateRejectsNonPositiveAndOversizeSizes) {
  style value;
  value.size_26_6 = 0;
  const auto zero = validate_style(value);
  ASSERT_FALSE(zero.has_value());
  EXPECT_EQ(zero.error().code, qcore::text::errors::kTextInvalidStyle);
  EXPECT_EQ(zero.error().category, qcore::text::errors::kCategory);

  value.size_26_6 = qcore::text::kMaxSize26_6 + 1;
  const auto oversize = validate_style(value);
  ASSERT_FALSE(oversize.has_value());
  EXPECT_EQ(oversize.error().code, qcore::text::errors::kTextInvalidStyle);
}

TEST(TextStyle, ValidateRejectsWeightsOutsideTheRange) {
  style value;
  value.weight = 99;
  EXPECT_FALSE(validate_style(value).has_value());
  value.weight = 901;
  EXPECT_FALSE(validate_style(value).has_value());
  value.weight = 900;
  EXPECT_TRUE(validate_style(value).has_value());
}

TEST(TextStyle, ValidateRejectsEmptyFamilyAndLanguage) {
  style value;
  value.font_family.clear();
  EXPECT_FALSE(validate_style(value).has_value());
  value.font_family = "IBM Plex Sans Arabic";
  value.language.clear();
  EXPECT_FALSE(validate_style(value).has_value());
}
