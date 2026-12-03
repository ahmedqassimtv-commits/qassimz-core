// qcore::json tests (Phase 05 PR 3): the extracted parser/serializer keep
// the bridge's strict behavior — these tests pin it at the new home.
#include <gtest/gtest.h>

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

}  // namespace
