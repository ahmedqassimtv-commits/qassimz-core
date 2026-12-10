// qcore-text shape() tests (ORDER 68 Stage A). The contract under test:
// empty text is an empty run, a bad style and bad UTF-8 are refused in that
// order, and everything else is honestly unavailable until Stage B.
#include <gtest/gtest.h>

#include <string>

#include "qcore/text/errors.hpp"
#include "qcore/text/shaped_run.hpp"

namespace {

using qcore::text::direction;
using qcore::text::shape;
using qcore::text::style;

}  // namespace

TEST(TextShape, EmptyStringShapesToAnEmptyRun) {
  const auto shaped = shape("", style{});
  ASSERT_TRUE(shaped.has_value());
  EXPECT_TRUE(shaped.value().glyphs.empty());
  EXPECT_EQ(qcore::text::width_26_6(shaped.value()), 0);
}

TEST(TextShape, EmptyRunKeepsTheStyleSnapshot) {
  style value;
  value.weight = 700;
  value.run_direction = direction::right_to_left;
  const auto shaped = shape("", value);
  ASSERT_TRUE(shaped.has_value());
  EXPECT_EQ(shaped.value().run_style, value);
  EXPECT_EQ(shaped.value().run_direction, direction::right_to_left);
}

TEST(TextShape, NonEmptyInputIsUnavailableInStageA) {
  const auto shaped = shape("abc", style{});
  ASSERT_FALSE(shaped.has_value());
  EXPECT_EQ(shaped.error().code, qcore::text::errors::kTextShapingUnavailable);
  EXPECT_EQ(shaped.error().category, qcore::text::errors::kCategory);
}

TEST(TextShape, InvalidUtf8IsRefusedBeforeAvailability) {
  // 0xFF never starts a code point; 0xC0 0x80 is the overlong form of NUL;
  // 0xED 0xA0 0x80 encodes a surrogate half. All three are malformed.
  const std::string stray("\xFF", 1);
  const std::string overlong("\xC0\x80", 2);
  const std::string surrogate("\xED\xA0\x80", 3);
  for (const std::string& input : {stray, overlong, surrogate}) {
    const auto shaped = shape(input, style{});
    ASSERT_FALSE(shaped.has_value());
    EXPECT_EQ(shaped.error().code, qcore::text::errors::kTextInvalidUtf8);
  }
}

TEST(TextShape, InvalidStyleIsRefusedBeforeTheTextIsRead) {
  style value;
  value.size_26_6 = 0;
  const std::string malformed("\xFF", 1);
  const auto shaped = shape(malformed, value);
  ASSERT_FALSE(shaped.has_value());
  EXPECT_EQ(shaped.error().code, qcore::text::errors::kTextInvalidStyle);
}

TEST(TextShape, WellFormedArabicReachesTheAvailabilityRefusal) {
  // U+0633 U+0644 U+0627 U+0645, each a two-byte sequence: well-formed, so
  // the answer is the Stage A availability refusal, not a UTF-8 error.
  const std::string arabic("\xD8\xB3\xD9\x84\xD8\xA7\xD9\x85", 8);
  const auto shaped = shape(arabic, style{});
  ASSERT_FALSE(shaped.has_value());
  EXPECT_EQ(shaped.error().code, qcore::text::errors::kTextShapingUnavailable);
}
