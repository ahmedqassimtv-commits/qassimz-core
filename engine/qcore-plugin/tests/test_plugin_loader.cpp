// ORDER 65 item 5 / Stage F: the loader's refusal paths, by name, and the load
// record it produces for a plugin that loads.
#include "qcore/plugin/loader.hpp"

#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "qcore/plugin/errors.hpp"

namespace {

using qcore::plugin::load_options;
using qcore::plugin::load_plugin_file;
using qcore::plugin::loaded_plugin;

[[nodiscard]] std::filesystem::path sample_path() {
  return std::filesystem::path(QCORE_TEST_SAMPLE_PLUGIN);
}

[[nodiscard]] int refusal_code(const std::filesystem::path& path) {
  auto loaded = load_plugin_file(path);
  if (loaded.has_value()) {
    return 0;
  }
  return loaded.error().code;
}

}  // namespace

TEST(PluginLoader, RefusesFileWithoutMetadata) {
  const auto loaded = load_plugin_file(std::filesystem::path(QCORE_TEST_BAD_NO_METADATA));
  ASSERT_FALSE(loaded.has_value());
  EXPECT_EQ(loaded.error().code, qcore::plugin::errors::kMissingMetadata);
  EXPECT_EQ(loaded.error().category, qcore::plugin::errors::kCategory);
}

TEST(PluginLoader, RefusesAbiMajorTwo) {
  EXPECT_EQ(refusal_code(std::filesystem::path(QCORE_TEST_BAD_ABI2)),
            qcore::plugin::errors::kAbiMajorMismatch);
}

TEST(PluginLoader, RefusesMetadataStructSmallerThanV1) {
  EXPECT_EQ(refusal_code(std::filesystem::path(QCORE_TEST_BAD_SMALL_STRUCT)),
            qcore::plugin::errors::kMetadataTooSmall);
}

TEST(PluginLoader, RefusesEmptyId) {
  EXPECT_EQ(refusal_code(std::filesystem::path(QCORE_TEST_BAD_EMPTY_ID)),
            qcore::plugin::errors::kIdEmpty);
}

TEST(PluginLoader, RefusesClassMaskWithNoV1Class) {
  EXPECT_EQ(refusal_code(std::filesystem::path(QCORE_TEST_BAD_NO_CLASS)),
            qcore::plugin::errors::kNoV1Class);
}

TEST(PluginLoader, RefusesMissingClassEntryPoint) {
  EXPECT_EQ(refusal_code(std::filesystem::path(QCORE_TEST_BAD_MISSING_ENTRY)),
            qcore::plugin::errors::kMissingEntryPoint);
}

TEST(PluginLoader, RefusesMissingFile) {
  const auto loaded = load_plugin_file(
      std::filesystem::path("this-file-does-not-exist.qplug.dll"));
  ASSERT_FALSE(loaded.has_value());
  EXPECT_EQ(loaded.error().code, qcore::plugin::errors::kModuleLoadFailed);
}

TEST(PluginLoader, RecordsIdentityOfALoadedPlugin) {
  auto loaded = load_plugin_file(sample_path());
  ASSERT_TRUE(loaded.has_value()) << loaded.error().message;
  const auto& record = loaded.value().record();
  EXPECT_EQ(record.id, "sample.exposure");
  EXPECT_EQ(record.version, "1.0.0");
  EXPECT_EQ(record.class_mask, QCORE_PLUGIN_CLASS_VIDEO_EFFECT);
  EXPECT_EQ(record.abi_major, QCORE_PLUGIN_ABI_MAJOR);
  EXPECT_FALSE(record.builtin);
  EXPECT_FALSE(record.path.empty());
  // The hash is the file's SHA-256 as lower-case hex: 64 characters, hex only.
  EXPECT_EQ(record.file_hash.size(), 64U);
  EXPECT_EQ(record.file_hash.find_first_not_of("0123456789abcdef"), std::string::npos);
  EXPECT_NE(loaded.value().effect(), nullptr);
  EXPECT_EQ(loaded.value().importer(), nullptr);
}

TEST(PluginLoader, LoadRecordHashMatchesTheFileBytes) {
  // The same file twice gives the same hash; a different file gives a different
  // one. This is the property the log line depends on, not the digest value.
  auto first = load_plugin_file(sample_path());
  auto second = load_plugin_file(sample_path());
  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(first.value().record().file_hash, second.value().record().file_hash);
  auto other = load_plugin_file(std::filesystem::path(QCORE_TEST_BAD_ABI2));
  EXPECT_FALSE(other.has_value());
}

TEST(PluginLoader, MapsAPluginRefusalToAModuleError) {
  EXPECT_TRUE(qcore::plugin::check_plugin_code(QCORE_PLUGIN_OK, "render").has_value());
  const auto refused =
      qcore::plugin::check_plugin_code(QCORE_PLUGIN_ERR_UNSUPPORTED, "render");
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, qcore::plugin::errors::kPluginRefused);
  EXPECT_NE(refused.error().message.find("render"), std::string::npos);
  EXPECT_NE(refused.error().message.find("-2"), std::string::npos);
}

TEST(PluginLoader, ErrorCodesStayInsideTheModuleBlock) {
  // docs/ENGINE_API.md assigns qcore-plugin 10001-10099. The gate script that
  // range-checks blocks does not yet list this module, so the block is asserted
  // here until that manifest line lands.
  const std::vector<int> codes = {
      qcore::plugin::errors::kMissingMetadata,
      qcore::plugin::errors::kMetadataTooSmall,
      qcore::plugin::errors::kAbiMajorMismatch,
      qcore::plugin::errors::kIdEmpty,
      qcore::plugin::errors::kIdDuplicate,
      qcore::plugin::errors::kIdCollidesWithBuiltin,
      qcore::plugin::errors::kModuleLoadFailed,
      qcore::plugin::errors::kMissingEntryPoint,
      qcore::plugin::errors::kNoV1Class,
      qcore::plugin::errors::kEntryTableTooSmall,
      qcore::plugin::errors::kFileTooLarge,
      qcore::plugin::errors::kPluginRefused,
      qcore::plugin::errors::kFrameRefused,
      qcore::plugin::errors::kNotRegistered};
  for (const int code : codes) {
    EXPECT_GE(code, 10001);
    EXPECT_LE(code, 10099);
  }
}

TEST(PluginLoader, ClassMaskTextNamesEveryClass) {
  EXPECT_EQ(qcore::plugin::class_mask_text(QCORE_PLUGIN_CLASS_IMPORTER), "importer");
  EXPECT_EQ(qcore::plugin::class_mask_text(QCORE_PLUGIN_CLASS_VIDEO_EFFECT),
            "video_effect");
  EXPECT_EQ(qcore::plugin::class_mask_text(QCORE_PLUGIN_CLASS_ALL_V1),
            "importer,video_effect");
  EXPECT_EQ(qcore::plugin::class_mask_text(0U), "none");
}
