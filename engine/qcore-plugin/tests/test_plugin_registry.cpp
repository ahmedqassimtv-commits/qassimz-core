// ORDER 65 item 5 / Stage F: the registry — built-ins first, one id space, a
// deterministic scan order, and a refused file that does not hide the good ones.
#include "qcore/plugin/registry.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "qcore/plugin/builtins.hpp"
#include "qcore/plugin/errors.hpp"

namespace {

namespace fs = std::filesystem;

class temp_directory {
 public:
  temp_directory() {
    static int counter = 0;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    path_ = fs::temp_directory_path() / ("qcore-plugin-test-" +
                                        std::to_string(++counter) + "-" +
                                        std::to_string(stamp));
    std::error_code ignored;
    fs::remove_all(path_, ignored);
    fs::create_directories(path_);
  }
  ~temp_directory() {
    std::error_code ignored;
    try {
      fs::remove_all(path_, ignored);
    } catch (...) {
      // Destructors must not throw. The error_code overload reports failures
      // through ignored; this guard exists because MSVC does not mark that
      // overload noexcept, so bugprone-exception-escape cannot see that it
      // cannot throw.
      ignored.clear();
    }
  }
  temp_directory(const temp_directory&) = delete;
  temp_directory& operator=(const temp_directory&) = delete;
  temp_directory(temp_directory&&) = delete;
  temp_directory& operator=(temp_directory&&) = delete;

  [[nodiscard]] const fs::path& path() const noexcept { return path_; }

  // The scan matches the platform's plugin suffix, so a copied file keeps it:
  // the same test then exercises the same rule on Windows and on Linux.
  void copy_in(const fs::path& source, const std::string& stem) const {
    std::error_code ignored;
    fs::copy_file(source,
                  path_ / (stem + std::string(qcore::plugin::plugin_file_extension())),
                  fs::copy_options::overwrite_existing, ignored);
  }

 private:
  fs::path path_;
};

}  // namespace

TEST(PluginRegistry, RegistersBuiltinsBeforeFiles) {
  temp_directory directory;
  directory.copy_in(fs::path(QCORE_TEST_SAMPLE_PLUGIN), "sample");
  qcore::plugin::plugin_registry registry;
  ASSERT_TRUE(qcore::plugin::register_builtins(registry).has_value());
  ASSERT_TRUE(registry.discover(directory.path()).has_value());
  ASSERT_EQ(registry.size(), 3U);
  EXPECT_EQ(registry.records()[0].id, qcore::plugin::kBuiltinImporterId);
  EXPECT_TRUE(registry.records()[0].builtin);
  EXPECT_EQ(registry.records()[1].id, qcore::plugin::kBuiltinEffectId);
  EXPECT_TRUE(registry.records()[1].builtin);
  EXPECT_EQ(registry.records()[2].id, "sample.exposure");
  EXPECT_FALSE(registry.records()[2].builtin);
}

TEST(PluginRegistry, LooksUpTablesById) {
  qcore::plugin::plugin_registry registry;
  ASSERT_TRUE(qcore::plugin::register_builtins(registry).has_value());
  EXPECT_NE(registry.find(qcore::plugin::kBuiltinEffectId), nullptr);
  EXPECT_NE(registry.effect(qcore::plugin::kBuiltinEffectId), nullptr);
  EXPECT_EQ(registry.importer(qcore::plugin::kBuiltinEffectId), nullptr);
  EXPECT_NE(registry.importer(qcore::plugin::kBuiltinImporterId), nullptr);
  EXPECT_EQ(registry.effect(qcore::plugin::kBuiltinImporterId), nullptr);
  EXPECT_EQ(registry.find("no.such.plugin"), nullptr);
}

TEST(PluginRegistry, RefusesTheSameIdTwice) {
  temp_directory directory;
  directory.copy_in(fs::path(QCORE_TEST_SAMPLE_PLUGIN), "sample");
  qcore::plugin::plugin_registry registry;
  ASSERT_TRUE(registry.discover(directory.path()).has_value());
  ASSERT_EQ(registry.size(), 1U);
  ASSERT_TRUE(registry.discover(directory.path()).has_value());
  EXPECT_EQ(registry.size(), 1U);
  ASSERT_EQ(registry.refusals().size(), 1U);
  EXPECT_EQ(registry.refusals()[0].error.code, qcore::plugin::errors::kIdDuplicate);
}

TEST(PluginRegistry, RefusesAFileThatCollidesWithABuiltin) {
  temp_directory directory;
  directory.copy_in(fs::path(QCORE_TEST_SAMPLE_PLUGIN), "sample");
  qcore::plugin::plugin_registry registry;
  ASSERT_TRUE(qcore::plugin::register_builtins(registry).has_value());
  // A built-in holding the sample's id must win over the file on disk.
  qcore::plugin::load_record squatter;
  squatter.id = "sample.exposure";
  squatter.name = "squatter";
  squatter.class_mask = QCORE_PLUGIN_CLASS_VIDEO_EFFECT;
  ASSERT_TRUE(registry
                  .add_builtin(squatter, nullptr,
                               registry.effect(qcore::plugin::kBuiltinEffectId))
                  .has_value());
  ASSERT_TRUE(registry.discover(directory.path()).has_value());
  EXPECT_EQ(registry.size(), 3U);
  ASSERT_EQ(registry.refusals().size(), 1U);
  EXPECT_EQ(registry.refusals()[0].error.code,
            qcore::plugin::errors::kIdCollidesWithBuiltin);
  EXPECT_EQ(registry.find("sample.exposure")->name, "squatter");
}

TEST(PluginRegistry, OneRefusedFileDoesNotHideTheGoodOne) {
  temp_directory directory;
  directory.copy_in(fs::path(QCORE_TEST_BAD_ABI2), "a-bad");
  directory.copy_in(fs::path(QCORE_TEST_SAMPLE_PLUGIN), "b-good");
  qcore::plugin::plugin_registry registry;
  ASSERT_TRUE(registry.discover(directory.path()).has_value());
  ASSERT_EQ(registry.size(), 1U);
  EXPECT_EQ(registry.records()[0].id, "sample.exposure");
  ASSERT_EQ(registry.refusals().size(), 1U);
  EXPECT_EQ(registry.refusals()[0].error.code,
            qcore::plugin::errors::kAbiMajorMismatch);
}

TEST(PluginRegistry, ScanOrderIsDeterministicAndCaseInsensitive) {
  temp_directory directory;
  directory.copy_in(fs::path(QCORE_TEST_SAMPLE_PLUGIN), "B");
  directory.copy_in(fs::path(QCORE_TEST_BAD_ERROR_RENDER), "a");
  qcore::plugin::plugin_registry first;
  qcore::plugin::plugin_registry second;
  ASSERT_TRUE(first.discover(directory.path()).has_value());
  ASSERT_TRUE(second.discover(directory.path()).has_value());
  ASSERT_EQ(first.size(), 2U);
  ASSERT_EQ(second.size(), 2U);
  EXPECT_EQ(first.records()[0].id, second.records()[0].id);
  EXPECT_EQ(first.records()[1].id, second.records()[1].id);
  // "a" sorts before "B" because the comparison is
  // case-insensitive, so the bad plugin's id comes first.
  EXPECT_EQ(first.records()[0].id, "bad.plugin");
}

TEST(PluginRegistry, AMissingDirectoryIsAnEmptyScan) {
  qcore::plugin::plugin_registry registry;
  const fs::path missing =
      fs::temp_directory_path() / "qcore-plugin-no-such-directory-12345";
  ASSERT_TRUE(registry.discover(missing).has_value());
  EXPECT_EQ(registry.size(), 0U);
  EXPECT_TRUE(registry.refusals().empty());
}
