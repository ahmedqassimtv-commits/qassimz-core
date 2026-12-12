// Portable tests for the PE structures the adapter reads: export table,
// resource directory and RT_VERSION (ORDER 66 Stage 1). Every image here is
// built in memory by tests/synthetic_pe.hpp; no Adobe binary is involved.
#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "qcore/plugin/aex/errors.hpp"
#include "qcore/plugin/aex/module.hpp"
#include "synthetic_pe.hpp"

namespace {

using qcore::plugin::aex::describe_image;
using qcore::plugin::aex::module_description;
using qcore::plugin::aex::test::make_version_resource;
using qcore::plugin::aex::test::pe_builder;

constexpr std::size_t kExportDirectoryRvaAt = 0xC8U;
constexpr std::size_t kResourceDirectoryRvaAt = 0xD8U;
constexpr std::size_t kOptionalMagicAt = 0x58U;

// Patching a field of a built image: a pointer to the field and its value,
// so the two arguments cannot be swapped by mistake.
void patch_u32(std::uint8_t* at, std::uint32_t value) {
  for (std::size_t i = 0; i < 4U; ++i) {
    at[i] = static_cast<std::uint8_t>((value >> (8U * i)) & 0xFFU);
  }
}

void patch_u16(std::uint8_t* at, std::uint16_t value) {
  const auto wide = static_cast<std::uint32_t>(value);
  at[0] = static_cast<std::uint8_t>(wide & 0xFFU);
  at[1] = static_cast<std::uint8_t>((wide >> 8U) & 0xFFU);
}

TEST(AexPe, RejectsBytesThatAreNotAPeImage) {
  const std::vector<std::uint8_t> not_a_pe(0x100U, 0x41U);
  const auto described = describe_image(not_a_pe, "not-a-pe.bin");
  ASSERT_FALSE(described.has_value());
  EXPECT_EQ(described.error().code, qcore::plugin::aex::errors::kPluginNotPeImage);
  EXPECT_EQ(described.error().category, "qcore.plugin");
}

TEST(AexPe, RejectsAnImageShorterThanADosHeader) {
  const std::vector<std::uint8_t> tiny = {'M', 'Z', 0x00};
  const auto described = describe_image(tiny, "tiny.bin");
  ASSERT_FALSE(described.has_value());
  EXPECT_EQ(described.error().code,
            qcore::plugin::aex::errors::kPluginImageTruncated);
}

TEST(AexPe, RejectsAnOptionalHeaderThatIsNeitherPe32NorPe32Plus) {
  std::vector<std::uint8_t> image = pe_builder().add_export("FilterMain").build();
  patch_u16(image.data() + (kOptionalMagicAt), 0x1234U);
  const auto described = describe_image(image, "bad-magic.aex");
  ASSERT_FALSE(described.has_value());
  EXPECT_EQ(described.error().code,
            qcore::plugin::aex::errors::kPluginImageUnsupported);
}

TEST(AexPe, ReadsExportNamesAndOrdinalsInTableOrder) {
  const std::vector<std::uint8_t> image = pe_builder()
                                              .add_export("FilterMain")
                                              .add_export("PluginDataEntryFunction")
                                              .add_export("RQSession")
                                              .build();
  const auto described = describe_image(image, "exports.aex");
  ASSERT_TRUE(described.has_value());
  const module_description& module = described.value();
  ASSERT_EQ(module.exports.size(), 3U);
  EXPECT_EQ(module.exports[0].name, "FilterMain");
  EXPECT_EQ(module.exports[0].ordinal, 1U);
  EXPECT_EQ(module.exports[1].name, "PluginDataEntryFunction");
  EXPECT_EQ(module.exports[1].ordinal, 2U);
  EXPECT_EQ(module.exports[2].name, "RQSession");
  EXPECT_EQ(module.exports[2].ordinal, 3U);
  EXPECT_TRUE(module.is_dll);
  EXPECT_TRUE(module.is_64_bit);
  EXPECT_EQ(module.machine, 0x8664U);
}

TEST(AexPe, AModuleWithNoExportsHasAnEmptyExportTable) {
  const std::vector<std::uint8_t> image = pe_builder().add_data("plain").build();
  const auto described = describe_image(image, "plain.aex");
  ASSERT_TRUE(described.has_value());
  EXPECT_TRUE(described.value().exports.empty());
}

TEST(AexPe, ReadsResourceTypesNamesAndLanguage) {
  const std::vector<std::uint8_t> image =
      pe_builder()
          .add_named_resource("PiPL", {1U, 2U, 3U, 4U})
          .add_id_resource(16U, {9U, 9U})
          .build();
  const auto described = describe_image(image, "resources.aex");
  ASSERT_TRUE(described.has_value());
  const module_description& module = described.value();
  ASSERT_EQ(module.resources.size(), 2U);
  const auto& pipl = module.resources[0];
  EXPECT_EQ(pipl.type_kind, qcore::plugin::aex::resource_name_kind::named);
  EXPECT_EQ(pipl.type_name, "PiPL");
  EXPECT_EQ(pipl.language, 0x409U);
  EXPECT_EQ(pipl.size, 4U);
  const auto& version = module.resources[1];
  EXPECT_EQ(version.type_kind, qcore::plugin::aex::resource_name_kind::id);
  EXPECT_EQ(version.type_id, 16U);
  EXPECT_EQ(version.size, 2U);
}

TEST(AexPe, ReadsTheVersionResourceStrings) {
  const std::vector<std::uint8_t> image =
      pe_builder()
          .add_id_resource(16U,
                           make_version_resource({{"CompanyName", "Synthetic"},
                                                  {"ProductVersion", "1.2.3"},
                                                  {"InternalName", "Fixture"}}))
          .build();
  const auto described = describe_image(image, "version.aex");
  ASSERT_TRUE(described.has_value());
  const auto& strings = described.value().version_strings;
  EXPECT_EQ(strings.at("CompanyName"), "Synthetic");
  EXPECT_EQ(strings.at("ProductVersion"), "1.2.3");
  EXPECT_EQ(strings.at("InternalName"), "Fixture");
}

TEST(AexPe, RefusesAnExportDirectoryOutsideTheImage) {
  std::vector<std::uint8_t> image = pe_builder().add_export("FilterMain").build();
  patch_u32(image.data() + (kExportDirectoryRvaAt), 0x7FFFFFFFU);
  const auto described = describe_image(image, "bad-exports.aex");
  ASSERT_FALSE(described.has_value());
  EXPECT_EQ(described.error().code,
            qcore::plugin::aex::errors::kPluginExportTableUnreadable);
}

TEST(AexPe, RefusesAResourceDirectoryOutsideTheImage) {
  std::vector<std::uint8_t> image =
      pe_builder().add_id_resource(16U, {1U, 2U}).build();
  patch_u32(image.data() + (kResourceDirectoryRvaAt), 0x7FFFFFFFU);
  const auto described = describe_image(image, "bad-resources.aex");
  ASSERT_FALSE(described.has_value());
  EXPECT_EQ(described.error().code,
            qcore::plugin::aex::errors::kPluginResourceTableUnreadable);
}

}  // namespace

TEST(AexPe, AVersionNodeCutOffByTheEndOfTheBlobReadsNoValue) {
  // A version blob whose root node's child starts at byte 92 and declares a
  // length of 200 in a 100-byte blob. The child's key runs into the last two
  // bytes, so the value cursor lands on 104 after align4 - past the end of the
  // blob. The reader clamps it, so the node parses with no value instead of
  // taking a subspan past the buffer.
  std::vector<std::uint8_t> blob(100U, 0U);
  const auto put16 = [&blob](std::size_t at, std::uint16_t value) {
    blob[at] = static_cast<std::uint8_t>(value & 0xFFU);
    blob[at + 1U] = static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
  };
  // Root: length 100, no value, type 0, and a 42-character key, so the header
  // (6) plus the key and its terminator (84 + 2) put the first child at 92.
  put16(0U, 100U);
  put16(2U, 0U);
  put16(4U, 0U);
  for (std::size_t i = 0; i < 42U; ++i) {
    blob[6U + (i * 2U)] = static_cast<std::uint8_t>('R');
  }
  // Child at 92: length 200 (past the blob), value length 2, type 1, key "A".
  put16(92U, 200U);
  put16(94U, 2U);
  put16(96U, 1U);
  blob[98U] = static_cast<std::uint8_t>('A');

  const std::vector<std::uint8_t> image =
      pe_builder().add_id_resource(16U, blob).build();
  const auto described = describe_image(image, "cut-off-version.aex");
  ASSERT_TRUE(described.has_value()) << described.error().message;
  const auto& strings = described.value().version_strings;
  ASSERT_EQ(strings.size(), 1U);
  EXPECT_EQ(strings.begin()->first, "A");
  EXPECT_TRUE(strings.begin()->second.empty());
}
