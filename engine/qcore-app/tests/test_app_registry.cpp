#include <gtest/gtest.h>

#include <filesystem>
#include <string>

#include "qcore/app/app_registry.hpp"
#include "qcore/error.hpp"

namespace {

std::string make_sample_manifest() {
  return R"({
    "schemaVersion": "1.0.0",
    "suiteName": "QASSIMZ Draft",
    "apps": [
      {
        "id": "qassimz-draft",
        "displayName": "QASSIMZ Draft",
        "adobeEquivalent": "Creative Cloud Desktop",
        "category": "manager",
        "wave": 0,
        "maturity": "L0",
        "status": "planned",
        "nativeExtension": null,
        "workerProfile": "suite-manager",
        "engineDependencies": ["qcore-host", "qcore-storage"]
      },
      {
        "id": "photodraft",
        "displayName": "PhotoDraft",
        "adobeEquivalent": "Adobe Photoshop",
        "category": "creative",
        "wave": 1,
        "maturity": "L0",
        "status": "planned",
        "nativeExtension": ".qpd",
        "workerProfile": "raster-imaging",
        "engineDependencies": ["qcore-image", "qcore-color"]
      }
    ]
  })";
}

TEST(AppRegistry, ParsesValidSuiteManifest) {
  auto res = qcore::app::app_registry::parse_manifest(make_sample_manifest());
  ASSERT_TRUE(res.has_value()) << res.error().to_string();

  const auto& reg = res.value();
  EXPECT_EQ(reg.schema_version(), "1.0.0");
  EXPECT_EQ(reg.suite_name(), "QASSIMZ Draft");
  ASSERT_EQ(reg.apps().size(), 2U);

  const auto& hub = reg.apps()[0];
  EXPECT_EQ(hub.id, "qassimz-draft");
  EXPECT_EQ(hub.category, qcore::app::app_category::manager);
  EXPECT_EQ(hub.wave, 0U);
  EXPECT_FALSE(hub.native_extension.has_value());

  const auto& photo = reg.apps()[1];
  EXPECT_EQ(photo.id, "photodraft");
  EXPECT_EQ(photo.category, qcore::app::app_category::creative);
  ASSERT_TRUE(photo.native_extension.has_value());
  EXPECT_EQ(photo.native_extension.value_or(""), ".qpd");
  EXPECT_EQ(photo.engine_dependencies.size(), 2U);
}

TEST(AppRegistry, FindsAppByIdAndReturnsNullWhenMissing) {
  auto res = qcore::app::app_registry::parse_manifest(make_sample_manifest());
  ASSERT_TRUE(res.has_value());

  const auto* found = res.value().find_by_id("photodraft");
  ASSERT_NE(found, nullptr);
  EXPECT_EQ(found->display_name, "PhotoDraft");
  EXPECT_EQ(res.value().find_by_id("nonexistent"), nullptr);
}

TEST(AppRegistry, FiltersAppsByWave) {
  auto res = qcore::app::app_registry::parse_manifest(make_sample_manifest());
  ASSERT_TRUE(res.has_value());

  const auto wave0 = res.value().apps_in_wave(0);
  ASSERT_EQ(wave0.size(), 1U);
  EXPECT_EQ(wave0[0]->id, "qassimz-draft");

  const auto wave1 = res.value().apps_in_wave(1);
  ASSERT_EQ(wave1.size(), 1U);
  EXPECT_EQ(wave1[0]->id, "photodraft");

  EXPECT_TRUE(res.value().apps_in_wave(4).empty());
}

TEST(AppRegistry, RejectsDuplicateAppIds) {
  const std::string dup = R"({
    "schemaVersion": "1.0.0",
    "suiteName": "QASSIMZ Draft",
    "apps": [
      {
        "id": "photodraft",
        "displayName": "PhotoDraft",
        "category": "creative",
        "wave": 1,
        "maturity": "L0",
        "status": "planned",
        "workerProfile": "raster-imaging"
      },
      {
        "id": "photodraft",
        "displayName": "PhotoDraft Duplicate",
        "category": "creative",
        "wave": 1,
        "maturity": "L0",
        "status": "planned",
        "workerProfile": "raster-imaging"
      }
    ]
  })";
  auto res = qcore::app::app_registry::parse_manifest(dup);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, qcore::errors::kInvalidArgument);
}

TEST(AppRegistry, RejectsInvalidAppIdCharacters) {
  EXPECT_TRUE(qcore::app::is_valid_app_id("photodraft"));
  EXPECT_TRUE(qcore::app::is_valid_app_id("qassimz-draft-2"));
  EXPECT_FALSE(qcore::app::is_valid_app_id(""));
  EXPECT_FALSE(qcore::app::is_valid_app_id("PhotoDraft"));
  EXPECT_FALSE(qcore::app::is_valid_app_id("../escape"));
  EXPECT_FALSE(qcore::app::is_valid_app_id("app/slash"));
}

TEST(AppRegistry, RejectsInvalidWaveOrMaturityOrCategory) {
  const std::string bad_wave = R"({
    "schemaVersion": "1.0.0",
    "suiteName": "QASSIMZ Draft",
    "apps": [
      {
        "id": "photodraft",
        "displayName": "PhotoDraft",
        "category": "creative",
        "wave": 9,
        "maturity": "L0",
        "status": "planned",
        "workerProfile": "raster-imaging"
      }
    ]
  })";
  EXPECT_FALSE(qcore::app::app_registry::parse_manifest(bad_wave).has_value());

  const std::string bad_maturity = R"({
    "schemaVersion": "1.0.0",
    "suiteName": "QASSIMZ Draft",
    "apps": [
      {
        "id": "photodraft",
        "displayName": "PhotoDraft",
        "category": "creative",
        "wave": 1,
        "maturity": "L9",
        "status": "planned",
        "workerProfile": "raster-imaging"
      }
    ]
  })";
  EXPECT_FALSE(
      qcore::app::app_registry::parse_manifest(bad_maturity).has_value());
}

TEST(AppRegistry, RejectsCorruptJsonAndEmptyApps) {
  EXPECT_FALSE(qcore::app::app_registry::parse_manifest("{bad json").has_value());
  const std::string empty_apps = R"({
    "schemaVersion": "1.0.0",
    "suiteName": "QASSIMZ Draft",
    "apps": []
  })";
  EXPECT_FALSE(
      qcore::app::app_registry::parse_manifest(empty_apps).has_value());
}

TEST(AppRegistry, ResolvesIsolatedAppPaths) {
  const std::filesystem::path root =
      std::filesystem::path("qassimz_root") / "apps";
  auto res = qcore::app::resolve_app_paths(root, "photodraft");
  ASSERT_TRUE(res.has_value());
  EXPECT_EQ(res.value().root, root / "photodraft");
  EXPECT_EQ(res.value().data_dir, root / "photodraft" / "data");
  EXPECT_EQ(res.value().settings_dir, root / "photodraft" / "settings");
  EXPECT_EQ(res.value().cache_dir, root / "photodraft" / "cache");
  EXPECT_EQ(res.value().recovery_dir, root / "photodraft" / "recovery");

  EXPECT_FALSE(qcore::app::resolve_app_paths({}, "photodraft").has_value());
  EXPECT_FALSE(qcore::app::resolve_app_paths(root, "../bad").has_value());
}

}  // namespace
