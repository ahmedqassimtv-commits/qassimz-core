// Portable tests for the PiPL property-list reader (ORDER 66 Stage 1).
//
// No fixture in hand carries a PiPL, so the resource is built here from the
// published envelope shape. These tests prove the reader's bounds and its
// decoding; they do not prove it against a real Adobe PiPL, and nothing here
// claims to (ORDER 66 section 8.5).
#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "qcore/plugin/aex/module.hpp"
#include "synthetic_pe.hpp"

namespace {

using qcore::plugin::aex::describe_image;
using qcore::plugin::aex::test::make_pipl;
using qcore::plugin::aex::test::pe_builder;

std::vector<std::uint8_t> image_with_pipl(std::vector<std::uint8_t> pipl) {
  return pe_builder()
      .add_export("EffectMainExtra")
      .add_named_resource("PiPL", std::move(pipl))
      .build();
}

TEST(AexPipl, ReadsKindNameAndCategory) {
  const auto described =
      describe_image(image_with_pipl(make_pipl("AEff", "Test Effect", "Test Category")),
                     "pipl.aex");
  ASSERT_TRUE(described.has_value());
  const auto& module = described.value();
  if (!module.pipl.has_value()) {
    ADD_FAILURE() << "pipl.aex: the PiPL was not read";
    return;
  }
  const auto& pipl = module.pipl.value();
  EXPECT_EQ(pipl.version, 0U);
  EXPECT_EQ(pipl.kind, "AEff");
  EXPECT_EQ(pipl.name, "Test Effect");
  EXPECT_EQ(pipl.category, "Test Category");
  ASSERT_EQ(pipl.properties.size(), 3U);
  EXPECT_EQ(pipl.properties[0].key, "kind");
  EXPECT_EQ(pipl.properties[0].size, 4U);
  EXPECT_EQ(pipl.properties[1].key, "name");
  EXPECT_EQ(pipl.properties[2].key, "catg");
}

TEST(AexPipl, ReadsASizeThatIncludesThePropertyHeader) {
  const auto described = describe_image(
      image_with_pipl(make_pipl("AEff", "Test Effect", "Test Category", true)),
      "pipl-sizes-with-header.aex");
  ASSERT_TRUE(described.has_value());
  const auto& module = described.value();
  if (!module.pipl.has_value()) {
    ADD_FAILURE() << "pipl-sizes-with-header.aex: the PiPL was not read";
    return;
  }
  const auto& pipl = module.pipl.value();
  EXPECT_EQ(pipl.kind, "AEff");
  EXPECT_EQ(pipl.name, "Test Effect");
}

TEST(AexPipl, ReportsAPiplThatRunsPastTheBufferInsteadOfFailingTheModule) {
  std::vector<std::uint8_t> pipl = make_pipl("AEff", "Test Effect", "Test Category");
  pipl.resize(20U);
  const auto described = describe_image(image_with_pipl(std::move(pipl)), "cut-pipl.aex");
  ASSERT_TRUE(described.has_value());
  const auto& module = described.value();
  EXPECT_FALSE(module.pipl.has_value());
  EXPECT_NE(module.parameters_note.find("does not parse"), std::string::npos);
}

TEST(AexPipl, ReportsAnAbsurdPropertyCountInsteadOfReadingPastTheBuffer) {
  std::vector<std::uint8_t> pipl(8U, 0U);
  pipl[4] = 0xFFU;
  pipl[5] = 0xFFU;
  const auto described = describe_image(image_with_pipl(std::move(pipl)), "absurd-pipl.aex");
  ASSERT_TRUE(described.has_value());
  EXPECT_FALSE(described.value().pipl.has_value());
}

}  // namespace
