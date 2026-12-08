// Portable tests for qcore-color preset schema, validator, and 12-preset
// catalogue (ORDER 64 Stage 4).
#include <gtest/gtest.h>

#include <string>

#include "qcore/color/errors.hpp"
#include "qcore/color/preset.hpp"

namespace {

using namespace qcore::color;

TEST(ColorPreset, CatalogueHasTwelveValidDocumentedPresets) {
  const auto& catalogue = catalogue_presets();
  EXPECT_EQ(catalogue.size(), 12U);
  for (const preset& item : catalogue) {
    EXPECT_FALSE(item.id.empty());
    EXPECT_FALSE(item.name.empty());
    EXPECT_FALSE(item.family.empty());
    EXPECT_FALSE(item.rationale.empty());
    const auto valid = validate_preset(item);
    EXPECT_TRUE(valid.has_value()) << item.id << ": " << valid.error().message;

    // Round-trip serialize -> parse.
    const std::string json = serialize_preset(item);
    const auto reparsed = parse_preset(json);
    ASSERT_TRUE(reparsed.has_value())
        << item.id << ": " << reparsed.error().message;
    EXPECT_EQ(reparsed.value().id, item.id);
    EXPECT_EQ(reparsed.value().effects.size(), item.effects.size());
    EXPECT_EQ(reparsed.value().output.format, item.output.format);
  }
}

TEST(ColorPreset, RejectsUnknownEffectOutOfRangeMissingAndUnsupportedFormat) {
  // Unknown effect id
  {
    const auto res = parse_preset(
        R"({"schema_version":1,"id":"bad1","effects":[{"id":"magic_glow"}],"output":{"format":"png16"}})");
    ASSERT_FALSE(res.has_value());
    EXPECT_EQ(res.error().code, errors::kUnknownEffect);
  }
  // Parameter out of declared range
  {
    const auto res = parse_preset(
        R"({"schema_version":1,"id":"bad2","effects":[{"id":"exposure","params":{"stops":99.0}}],"output":{"format":"png16"}})");
    ASSERT_FALSE(res.has_value());
    EXPECT_EQ(res.error().code, errors::kParameterOutOfRange);
  }
  // Missing required field ("output")
  {
    const auto res = parse_preset(
        R"({"schema_version":1,"id":"bad3","effects":[]})");
    ASSERT_FALSE(res.has_value());
    EXPECT_EQ(res.error().code, errors::kMissingField);
  }
  // Unsupported schema version
  {
    const auto res = parse_preset(
        R"({"schema_version":99,"id":"bad4","effects":[],"output":{"format":"png16"}})");
    ASSERT_FALSE(res.has_value());
    EXPECT_EQ(res.error().code, errors::kUnsupportedSchemaVersion);
  }
  // Output format this build cannot encode (e.g. video codec)
  {
    const auto res = parse_preset(
        R"({"schema_version":1,"id":"bad5","effects":[],"output":{"format":"prores422hq"}})");
    ASSERT_FALSE(res.has_value());
    EXPECT_EQ(res.error().code, errors::kUnsupportedOutputFormat);
  }
}

}  // namespace
