// qcore-project class_id tests (ORDER 65 item 2, Stage C).
//
// The expected bytes below are read straight off the text form, digit pair by
// digit pair, in the order the digits appear: 6a 15 d9 03 87 39 11 d5 af 2d
// 9b 78 55 ad 89 74. Nothing reorders them as a Windows GUID would.
#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "qcore/error.hpp"
#include "qcore/project/class_id.hpp"
#include "qcore/project/errors.hpp"

namespace {

using qcore::project::class_id;

constexpr const char* kSequenceClass = "6a15d903-8739-11d5-af2d-9b7855ad8974";

}  // namespace

TEST(ProjectClassId, ParsesDashedFormAndRoundTrips) {
  const auto parsed = class_id::parse(kSequenceClass);
  ASSERT_TRUE(parsed.has_value());
  const std::uint8_t expected[16] = {0x6a, 0x15, 0xd9, 0x03, 0x87, 0x39,
                                     0x11, 0xd5, 0xaf, 0x2d, 0x9b, 0x78,
                                     0x55, 0xad, 0x89, 0x74};
  for (std::size_t i = 0; i < 16; ++i) {
    EXPECT_EQ(parsed.value().bytes[i], expected[i]) << "byte " << i;
  }
  EXPECT_EQ(parsed.value().to_string(), kSequenceClass);
  EXPECT_FALSE(parsed.value().is_zero());
}

TEST(ProjectClassId, ParsesUndashedFormToTheSameBytes) {
  const auto dashed = class_id::parse(kSequenceClass);
  const auto undashed = class_id::parse("6a15d903873911d5af2d9b7855ad8974");
  ASSERT_TRUE(dashed.has_value());
  ASSERT_TRUE(undashed.has_value());
  EXPECT_TRUE(dashed.value() == undashed.value());
}

TEST(ProjectClassId, RejectsMalformedText) {
  // 35 characters, a dash in the wrong place, a non-hex digit, and 33 digits.
  const char* refused[] = {
      "6a15d903-8739-11d5-af2d-9b7855ad897",
      "6a15d90-38739-11d5-af2d-9b7855ad8974",
      "6a15d903-8739-11d5-af2d-9b7855ad897g",
      "6a15d903873911d5af2d9b7855ad89741",
      "",
  };
  for (const char* text : refused) {
    const auto parsed = class_id::parse(text);
    ASSERT_FALSE(parsed.has_value()) << text;
    EXPECT_EQ(parsed.error().code, qcore::errors::kInvalidArgument) << text;
    EXPECT_STREQ(parsed.error().category.c_str(),
                 qcore::project::errors::kCategory);
  }
}

TEST(ProjectClassId, ComparesByteWise) {
  auto first = class_id::parse(kSequenceClass);
  auto second = class_id::parse(kSequenceClass);
  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  EXPECT_TRUE(first.value() == second.value());

  // The last byte 0x74 becomes 0x75: the comparison has to see it.
  class_id changed = second.value();
  changed.bytes[15] = 0x75;
  EXPECT_FALSE(first.value() == changed);
  EXPECT_TRUE(first.value() < changed);
}

TEST(ProjectClassId, DefaultIsZero) {
  const class_id empty{};
  EXPECT_TRUE(empty.is_zero());
  EXPECT_EQ(empty.to_string(), "00000000-0000-0000-0000-000000000000");
  const auto parsed = class_id::parse(empty.to_string());
  ASSERT_TRUE(parsed.has_value());
  EXPECT_TRUE(parsed.value().is_zero());
}
