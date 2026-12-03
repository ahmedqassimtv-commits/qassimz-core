// qcore::json tests (Phase 05 PR 3): the extracted parser/serializer keep
// the bridge's strict behavior — these tests pin it at the new home.
#include <gtest/gtest.h>

#include <limits>
#include <string>

#include "qcore/json/json.hpp"

namespace {

using qcore::json::parse;
using qcore::json::value;

TEST(Json, ParsesObjectAndRoundTrips) {
  auto parsed = parse("{\"a\":1,\"b\":\"x\",\"c\":true,\"d\":null}");
  ASSERT_TRUE(parsed.has_value()) << parsed.error().to_string();
  EXPECT_EQ(parsed.value().to_string(),
            "{\"a\":1,\"b\":\"x\",\"c\":true,\"d\":null}");
}

TEST(Json, NestedObjectsAndEscapes) {
  auto parsed = parse("{\"outer\":{\"inner\":\"a\\nb\\u0041\"}}");
  ASSERT_TRUE(parsed.has_value());
  const value* outer = parsed.value().find("outer");
  ASSERT_NE(outer, nullptr);
  const value* inner = outer->find("inner");
  ASSERT_NE(inner, nullptr);
  EXPECT_EQ(inner->as_string(), "a\nbA");
}

TEST(Json, RejectsArrays) {
  auto parsed = parse("[1,2,3]");
  ASSERT_FALSE(parsed.has_value());
  EXPECT_NE(parsed.error().message.find("bad_json:"), std::string::npos);
}

TEST(Json, RejectsDuplicateKeys) {
  auto parsed = parse("{\"a\":1,\"a\":2}");
  EXPECT_FALSE(parsed.has_value());
}

TEST(Json, RejectsTrailingData) {
  auto parsed = parse("{} extra");
  EXPECT_FALSE(parsed.has_value());
}

TEST(Json, RejectsDeepNesting) {
  std::string deep = "{\"a\":";
  for (int i = 0; i < 40; ++i) {
    deep += "{\"a\":";
  }
  deep += "1";
  for (int i = 0; i < 41; ++i) {
    deep += "}";
  }
  auto parsed = parse(deep);
  EXPECT_FALSE(parsed.has_value());
}

TEST(Json, NumbersRoundTrip) {
  auto parsed = parse("{\"i\":-42,\"f\":1.5,\"big\":9007199254740991}");
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(parsed.value().find("i")->as_number(), -42.0);
  EXPECT_EQ(parsed.value().find("f")->as_number(), 1.5);
  EXPECT_EQ(parsed.value().to_string(),
            "{\"i\":-42,\"f\":1.5,\"big\":9007199254740991}");
}

TEST(Json, BuildsAndSerializesDeterministically) {
  value::object_type root;
  root.emplace_back("v", value::integer(1));
  root.emplace_back("ok", value::boolean(true));
  root.emplace_back("name", value::string("قاسم"));
  const value doc = value::object(std::move(root));
  EXPECT_EQ(doc.to_string(), "{\"v\":1,\"ok\":true,\"name\":\"قاسم\"}");
}

TEST(Json, FindMissingKeyReturnsNull) {
  auto parsed = parse("{\"a\":1}");
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(parsed.value().find("nope"), nullptr);
}

TEST(Json, RejectsMalformedInputs) {
  EXPECT_FALSE(parse("").has_value());
  EXPECT_FALSE(parse("{").has_value());
  EXPECT_FALSE(parse("{\"a\":}").has_value());
  EXPECT_FALSE(parse("{\"a\":01}").has_value());
  EXPECT_FALSE(parse("nul").has_value());
}

// JSON-01 (defect sweep Commit 3): the public number() factory
// rejects NaN/Inf (programmer error: QCORE_VERIFY abort, same macro
// as BASE-02), and the as_*() accessors abort on a wrong kind in
// every build instead of asserting only in debug.
TEST(JsonDeathTest, NumberRejectsNaN) {
  EXPECT_DEATH(static_cast<void>(value::number(
                   std::numeric_limits<double>::quiet_NaN())),
               "QCORE_VERIFY");
}

TEST(JsonDeathTest, NumberRejectsInf) {
  EXPECT_DEATH(static_cast<void>(value::number(
                   std::numeric_limits<double>::infinity())),
               "QCORE_VERIFY");
}

TEST(JsonDeathTest, AsStringOnNumberAborts) {
  const value v = value::number(1.5);
  EXPECT_DEATH(static_cast<void>(v.as_string()), "QCORE_VERIFY");
}

TEST(JsonDeathTest, AsNumberOnStringAborts) {
  const value v = value::string("x");
  EXPECT_DEATH(static_cast<void>(v.as_number()), "QCORE_VERIFY");
}

// Parser input errors stay errors (no abort): a literal that
// overflows double is rejected, never stored as Inf.
TEST(Json, ParseRejectsOverflowingNumber) {
  EXPECT_FALSE(parse("1e999").has_value());
  EXPECT_FALSE(parse("-1e999").has_value());
}

}  // namespace
