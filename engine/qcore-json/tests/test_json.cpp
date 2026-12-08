// qcore::json tests (Phase 05 PR 3): the extracted parser/serializer keep
// the bridge's strict behavior — these tests pin it at the new home.
#include <gtest/gtest.h>

#include <cstdint>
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

TEST(Json, ParsesArraysWhenEnabled) {
  const qcore::json::parse_options opts{.allow_arrays = true};
  const auto parsed = parse("[1,\"two\",true,null,[]]", opts);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().to_string();
  ASSERT_TRUE(parsed.value().is_array());
  const auto& elems = parsed.value().as_array();
  ASSERT_EQ(elems.size(), 5U);
  EXPECT_EQ(elems[0].as_number(), 1.0);
  EXPECT_EQ(elems[1].as_string(), "two");
  EXPECT_TRUE(elems[2].as_boolean());
  EXPECT_TRUE(elems[3].is_null());
  EXPECT_TRUE(elems[4].is_array());
  EXPECT_TRUE(elems[4].as_array().empty());
  EXPECT_EQ(parsed.value().to_string(), "[1,\"two\",true,null,[]]");
}

TEST(Json, NestedArraysAndObjectsRoundTrip) {
  const qcore::json::parse_options opts{.allow_arrays = true};
  const std::string text = "{\"effects\":[{\"id\":\"exposure\",\"stops\":1.5}]}";
  const auto parsed = parse(text, opts);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().to_string();
  EXPECT_EQ(parsed.value().to_string(), text);
}

TEST(Json, RejectsMalformedAndDeepArrays) {
  const qcore::json::parse_options opts{.allow_arrays = true};
  EXPECT_FALSE(parse("[1,]", opts).has_value());
  EXPECT_FALSE(parse("[1 2]", opts).has_value());
  EXPECT_FALSE(parse("[", opts).has_value());
  std::string deep;
  for (int i = 0; i < 40; ++i) {
    deep.push_back('[');
  }
  for (int i = 0; i < 40; ++i) {
    deep.push_back(']');
  }
  EXPECT_FALSE(parse(deep, opts).has_value());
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
// F-17 (Order 49 Batch 5): number parsing must not depend on the
// C locale's decimal separator. Under a comma-decimal locale the
// old std::strtod conversion parsed "1.5" as 1 and failed the
// full-consumption check; the C-locale strtod wrapper always uses '.'.
// The test installs a comma-decimal locale when the platform
// offers one (Windows CI: de-DE; glibc images vary) and asserts
// the parse there; where no comma locale exists it still pins the
// behaviour under the active locale. It never skips.
TEST(Json, F17_NumberParsingIgnoresDecimalSeparatorLocale) {
  const char* previous = std::setlocale(LC_NUMERIC, nullptr);
  const std::string previous_name = previous != nullptr ? previous : "C";
  bool comma_locale_active = false;
  for (const char* candidate :
       {"de-DE", "de_DE.UTF-8", "de_DE", "fr-FR", "fr_FR.UTF-8", "ar-EG",
        "ar_EG.UTF-8"}) {
    if (std::setlocale(LC_NUMERIC, candidate) != nullptr) {
      const std::lconv* conv = std::localeconv();
      if (conv != nullptr && conv->decimal_point != nullptr &&
          conv->decimal_point[0] == ',') {
        comma_locale_active = true;
        break;
      }
    }
  }
  const auto parsed = parse("{\"v\":1.5,\"e\":-2.25e2,\"u\":1e-999}");
  std::setlocale(LC_NUMERIC, previous_name.c_str());
  ASSERT_TRUE(parsed.has_value()) << parsed.error().to_string();
  EXPECT_EQ(parsed.value().find("v")->as_number(), 1.5);
  EXPECT_EQ(parsed.value().find("e")->as_number(), -225.0);
  EXPECT_EQ(parsed.value().find("u")->as_number(), 0.0);
  // Recorded for the run report: whether the comma-locale path
  // actually executed on this platform.
  std::cout << "F17 comma_locale_active=" << comma_locale_active << "\n";
}

TEST(Json, ParseRejectsOverflowingNumber) {
  EXPECT_FALSE(parse("1e999").has_value());
  EXPECT_FALSE(parse("-1e999").has_value());
}

// qcore-json integer defect: integer()/unsigned_integer() cast int64 to
// double, so a value above 2^53 came back rounded. The exact value is
// kept, printed and readable; as_number() stays the documented lossy
// double view.
TEST(Json, IntegerAboveTwoToTheFiftyThreeKeepsEveryDigit) {
  constexpr std::int64_t kAbove = 9007199254740993;  // 2^53 + 1
  const value built = value::integer(kAbove);
  ASSERT_TRUE(built.is_integer());
  EXPECT_EQ(built.to_string(), "9007199254740993");
  const auto exact = built.as_integer();
  ASSERT_TRUE(exact.has_value()) << exact.error().to_string();
  EXPECT_EQ(exact.value(), kAbove);
  // The double view is the documented lossy accessor, not the value.
  EXPECT_EQ(built.as_number(), 9007199254740992.0);
}

TEST(Json, UnsignedIntegerAboveTwoToTheFiftyThreeKeepsEveryDigit) {
  constexpr std::uint64_t kMax = 18446744073709551615ULL;
  const value built = value::unsigned_integer(kMax);
  EXPECT_EQ(built.to_string(), "18446744073709551615");
  const auto exact = built.as_unsigned_integer();
  ASSERT_TRUE(exact.has_value()) << exact.error().to_string();
  EXPECT_EQ(exact.value(), kMax);
  // Wider than int64: reported, never wrapped or rounded.
  EXPECT_FALSE(built.as_integer().has_value());
}

TEST(Json, ParsedIntegerLiteralKeepsEveryDigit) {
  auto parsed = parse(
      "{\"signed\":9007199254740993,"
      "\"unsigned\":18446744073709551615}");
  ASSERT_TRUE(parsed.has_value()) << parsed.error().to_string();
  const value* signed_field = parsed.value().find("signed");
  ASSERT_NE(signed_field, nullptr);
  EXPECT_TRUE(signed_field->is_integer());
  EXPECT_EQ(signed_field->to_string(), "9007199254740993");
  const auto signed_exact = signed_field->as_integer();
  ASSERT_TRUE(signed_exact.has_value()) << signed_exact.error().to_string();
  EXPECT_EQ(signed_exact.value(), 9007199254740993LL);
  const value* unsigned_field = parsed.value().find("unsigned");
  ASSERT_NE(unsigned_field, nullptr);
  EXPECT_EQ(unsigned_field->to_string(), "18446744073709551615");
  const auto unsigned_exact = unsigned_field->as_unsigned_integer();
  ASSERT_TRUE(unsigned_exact.has_value())
      << unsigned_exact.error().to_string();
  EXPECT_EQ(unsigned_exact.value(), 18446744073709551615ULL);
}

TEST(Json, AsIntegerRejectsFractionalAndOutOfRangeValues) {
  EXPECT_FALSE(value::number(1.5).as_integer().has_value());
  EXPECT_FALSE(value::number(-0.5).as_unsigned_integer().has_value());
  EXPECT_FALSE(value::number(1e300).as_integer().has_value());
  EXPECT_FALSE(value::integer(-1).as_unsigned_integer().has_value());
  const auto whole = value::number(2.0).as_integer();
  ASSERT_TRUE(whole.has_value()) << whole.error().to_string();
  EXPECT_EQ(whole.value(), 2);
  // A fractional literal keeps the double path and prints as before.
  auto fractional = parse("1.5");
  ASSERT_TRUE(fractional.has_value());
  EXPECT_FALSE(fractional.value().is_integer());
  EXPECT_EQ(fractional.value().to_string(), "1.5");
}

}  // namespace
