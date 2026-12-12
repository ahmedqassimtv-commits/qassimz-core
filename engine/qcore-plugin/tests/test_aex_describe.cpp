// Portable tests for plugin classification, the metadata entry, the
// localization table and the parameter-reporting rules (ORDER 66 Stage 1).
#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "qcore/plugin/aex/module.hpp"
#include "synthetic_pe.hpp"

namespace {

using qcore::plugin::aex::describe_file;
using qcore::plugin::aex::describe_image;
using qcore::plugin::aex::plugin_family;
using qcore::plugin::aex::test::pe_builder;

TEST(AexDescribe, ClassifiesAnEffectFromEffectMainExtra) {
  const std::vector<std::uint8_t> image =
      pe_builder().add_export("EffectMainExtra").add_export("PluginDataEntryFunction").build();
  const auto described = describe_image(image, "effect.aex");
  ASSERT_TRUE(described.has_value());
  EXPECT_EQ(described.value().family, plugin_family::ae_effect);
  EXPECT_EQ(described.value().family_reason, "exports EffectMainExtra");
  ASSERT_EQ(described.value().dispatch_entries.size(), 1U);
}

TEST(AexDescribe, ClassifiesAModuleThatExportsBothExtraEntryPoints) {
  const std::vector<std::uint8_t> image = pe_builder()
                                             .add_export("EffectMainExtra")
                                             .add_export("EffectMainExtra2")
                                             .add_export("PluginDataEntryFunction")
                                             .build();
  const auto described = describe_image(image, "both.aex");
  ASSERT_TRUE(described.has_value());
  EXPECT_EQ(described.value().family, plugin_family::ae_effect);
  EXPECT_EQ(described.value().dispatch_entries.size(), 2U);
}

TEST(AexDescribe, ClassifiesAPremiereVideoFilterFromFilterMain) {
  const std::vector<std::uint8_t> image =
      pe_builder().add_export("FilterMain").add_export("PluginDataEntryFunction").build();
  const auto described = describe_image(image, "filter.aex");
  ASSERT_TRUE(described.has_value());
  EXPECT_EQ(described.value().family, plugin_family::premiere_video_filter);
}

TEST(AexDescribe, KeepsAModuleWithNoKnownEntryAsUnknownRatherThanFailing) {
  const std::vector<std::uint8_t> image =
      pe_builder().add_export("SomeOtherEntry").build();
  const auto described = describe_image(image, "unknown.aex");
  ASSERT_TRUE(described.has_value());
  EXPECT_EQ(described.value().family, plugin_family::unknown);
  EXPECT_NE(described.value().family_reason.find("SomeOtherEntry"),
            std::string::npos);
}

TEST(AexDescribe, FindsTheMetadataEntryByName) {
  const std::vector<std::uint8_t> image = pe_builder()
                                             .add_export("EffectMainExtra")
                                             .add_export("PluginDataEntryFunction2")
                                             .build();
  const auto described = describe_image(image, "metadata.aex");
  ASSERT_TRUE(described.has_value());
  if (!described.value().metadata_entry.has_value()) {
    ADD_FAILURE() << "metadata.aex: the metadata entry was not read";
    return;
  }
  const auto& metadata_entry = described.value().metadata_entry.value();
  EXPECT_EQ(metadata_entry.name, "PluginDataEntryFunction2");
}

TEST(AexDescribe, RecordsTheGpuEntryWithoutClassifyingTheModule) {
  const std::vector<std::uint8_t> image =
      pe_builder().add_export("xGPUFilterEntry").build();
  const auto described = describe_image(image, "gpu.aex");
  ASSERT_TRUE(described.has_value());
  EXPECT_EQ(described.value().family, plugin_family::unknown);
  ASSERT_EQ(described.value().gpu_entries.size(), 1U);
  EXPECT_EQ(described.value().gpu_entries[0].name, "xGPUFilterEntry");
}

TEST(AexDescribe, ReadsTheEffectNameAndCategoryFromTheLocalizationTable) {
  const std::vector<std::uint8_t> image = pe_builder()
                                             .add_export("EffectMainExtra")
                                             .add_data("$$$/AE/Effect/Name/AddGrain=Add Grain")
                                             .add_data("$$$/MediaCore/FiltersAndEffects/"
                                                       "Category/NoiseAndGrain=Noise & Grain")
                                             .build();
  const auto described = describe_image(image, "names.aex");
  ASSERT_TRUE(described.has_value());
  EXPECT_EQ(described.value().effect_name, "Add Grain");
  EXPECT_EQ(described.value().effect_category, "Noise & Grain");
}

TEST(AexDescribe, KeepsTheLabelTableOutOfTheParameterList) {
  const std::vector<std::uint8_t> image = pe_builder()
                                             .add_export("EffectMainExtra")
                                             .add_data("$$$/AE/Add_Grain/LStr/0000=Add film grain")
                                             .add_data("$$$/AE/Add_Grain/LStr/0002=Preview|Blending Matte")
                                             .add_data("$$$/AE/Add_Grain/LStr/0001=Viewing Mode")
                                             .add_data("$$$/AE/Add_Grain/LStr/0016=Size")
                                             .build();
  const auto described = describe_image(image, "labels.aex");
  ASSERT_TRUE(described.has_value());
  const auto& module = described.value();
  // The label table is reported as labels, in table order, and never as the
  // parameter declaration: index 0 is the description and a '|' value is a
  // popup item list, so neither is a label.
  ASSERT_EQ(module.parameter_labels.size(), 2U);
  EXPECT_EQ(module.parameter_labels[0].table_index, 1U);
  EXPECT_EQ(module.parameter_labels[0].text, "Viewing Mode");
  EXPECT_EQ(module.parameter_labels[1].table_index, 16U);
  EXPECT_EQ(module.parameter_labels[1].text, "Size");
  EXPECT_TRUE(module.parameters.empty());
  EXPECT_NE(module.parameters_note.find("not a declaration"), std::string::npos);
  EXPECT_EQ(module.localization_strings.size(), 4U);
}

TEST(AexDescribe, ReportsNoParameterListWhenTheFileStatesNone) {
  const std::vector<std::uint8_t> image =
      pe_builder().add_export("EffectMainExtra").build();
  const auto described = describe_image(image, "no-parameters.aex");
  ASSERT_TRUE(described.has_value());
  const auto& module = described.value();
  EXPECT_TRUE(module.parameters.empty());
  EXPECT_TRUE(module.parameter_labels.empty());
  EXPECT_NE(module.parameters_note.find("metadata entry"), std::string::npos);
}

TEST(AexDescribe, RefusesAFileThatDoesNotExist) {
  const auto described = describe_file("/nonexistent/plugin.aex");
  ASSERT_FALSE(described.has_value());
  EXPECT_EQ(described.error().code,
            qcore::plugin::aex::errors::kPluginFileUnreadable);
}

}  // namespace

TEST(AexDescribe, RecordsASuiteNameThatEndsInTheSixCharacterSuffix) {
  // The suffix is " Suite", six characters. A five-character comparison against
  // a six-character literal never matched, so no suite name was ever recorded;
  // now a run that ends in the suffix lands in named_suites, and one that only
  // contains the word does not.
  const std::vector<std::uint8_t> image =
      pe_builder()
          .add_export("EffectMainExtra")
          .add_data("Adobe Photoshop Suite")
          .add_data("Suite Peekaboo")
          .build();
  const auto described = describe_image(image, "suite.aex");
  ASSERT_TRUE(described.has_value());
  ASSERT_EQ(described.value().named_suites.size(), 1U);
  EXPECT_EQ(described.value().named_suites[0], "Adobe Photoshop Suite");
}
