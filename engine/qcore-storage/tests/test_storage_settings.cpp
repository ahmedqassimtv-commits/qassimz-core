// Settings store tests (Phase 05 PR 3): round trips, backup recovery,
// schema versioning, and secret-field handling.
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>

#include "qcore/error.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/storage/errors.hpp"
#include "qcore/storage/settings_store.hpp"

namespace {

class SettingsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("qassimz-settings-" +
            std::to_string(::testing::UnitTest::GetInstance()
                               ->current_test_info()
                               ->line()));
    std::filesystem::create_directories(dir_);
    path_ = dir_ / "settings.json";
  }
  void TearDown() override { std::filesystem::remove_all(dir_); }

  void write_raw(const std::filesystem::path& p, const std::string& text) {
    std::ofstream(p, std::ios::binary) << text;
  }
  std::string read_raw(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return {std::istreambuf_iterator<char>(in),
            std::istreambuf_iterator<char>()};
  }

  std::filesystem::path dir_;
  std::filesystem::path path_;
};

TEST_F(SettingsTest, MissingFileYieldsDefaults) {
  auto loaded = qcore::storage::settings_store::load(path_);
  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(loaded.value().schema_version(), 1);
  EXPECT_EQ(loaded.value().find_string("theme").value_or("green"), "green");
  EXPECT_FALSE(loaded.value().recovered_from_backup());
}

TEST_F(SettingsTest, RoundTripTypedValues) {
  {
    auto loaded = qcore::storage::settings_store::load(path_);
    ASSERT_TRUE(loaded.has_value());
    auto store = std::move(loaded).take_value();
    ASSERT_TRUE(store.set_string("theme", "red").has_value());
    ASSERT_TRUE(store.set_bool("fullscreen", true).has_value());
    ASSERT_TRUE(store.set_integer("volume", 7).has_value());
    ASSERT_TRUE(store.set_number("scale", 1.5).has_value());
    ASSERT_TRUE(store.save().has_value());
  }
  auto reloaded = qcore::storage::settings_store::load(path_);
  ASSERT_TRUE(reloaded.has_value());
  EXPECT_EQ(reloaded.value().find_string("theme").value_or(""), "red");
  EXPECT_TRUE(reloaded.value().find_bool("fullscreen").value_or(false));
  EXPECT_EQ(reloaded.value().find_number("volume").value_or(0), 7.0);
  EXPECT_EQ(reloaded.value().find_number("scale").value_or(0), 1.5);
  EXPECT_EQ(read_raw(path_).substr(0, 20), "{\"schema_version\":1,");
}

#if !defined(_WIN32)
TEST_F(SettingsTest, SettingsReadRejectsSymlink) {
  // STO-03: reading settings must reject symlinks / reparse points.
  const auto outside = dir_ / "outside.json";
  write_raw(outside, "{\"schema_version\":1,\"theme\":\"hijacked\"}");
  std::filesystem::create_symlink(outside, path_);

  auto loaded = qcore::storage::settings_store::load(path_);
  ASSERT_FALSE(loaded.has_value());
  EXPECT_EQ(loaded.error().code,
            qcore::security::errors::kSecurityReparsePointRejected);
}
#endif

TEST_F(SettingsTest, SettingsRejectsReservedAndOutOfRange) {
  // STO-09: reject invalid schema_version (0, negative, huge), reserved
  // keys ("schema_version", ""), non-finite doubles, and out-of-range ints.
  write_raw(path_, "{\"schema_version\":0}");
  auto zero_ver = qcore::storage::settings_store::load(path_);
  ASSERT_FALSE(zero_ver.has_value());
  EXPECT_EQ(zero_ver.error().code,
            qcore::storage::errors::kStorageSettingsInvalid);

  write_raw(path_, "{\"schema_version\":-5}");
  auto neg_ver = qcore::storage::settings_store::load(path_);
  ASSERT_FALSE(neg_ver.has_value());
  EXPECT_EQ(neg_ver.error().code,
            qcore::storage::errors::kStorageSettingsInvalid);

  write_raw(path_, "{\"schema_version\":99999999999999999999}");
  auto huge_ver = qcore::storage::settings_store::load(path_);
  ASSERT_FALSE(huge_ver.has_value());
  EXPECT_EQ(huge_ver.error().code,
            qcore::storage::errors::kStorageSettingsInvalid);

  std::filesystem::remove(path_);
  auto loaded = qcore::storage::settings_store::load(path_);
  ASSERT_TRUE(loaded.has_value());
  auto store = std::move(loaded).take_value();

  EXPECT_EQ(store.set_string("schema_version", "99").error().code,
            qcore::errors::kInvalidArgument);
  EXPECT_EQ(store.set_integer("schema_version", 99).error().code,
            qcore::errors::kInvalidArgument);
  EXPECT_EQ(store.set_string("", "empty-key").error().code,
            qcore::errors::kInvalidArgument);
  EXPECT_EQ(
      store.set_number("nan", std::numeric_limits<double>::quiet_NaN())
          .error()
          .code,
      qcore::errors::kInvalidArgument);
  EXPECT_EQ(
      store.set_number("inf", std::numeric_limits<double>::infinity())
          .error()
          .code,
      qcore::errors::kInvalidArgument);
  EXPECT_EQ(
      store.set_integer("too_big", std::numeric_limits<std::int64_t>::max())
          .error()
          .code,
      qcore::errors::kInvalidArgument);
  EXPECT_EQ(
      store.set_integer("too_small", std::numeric_limits<std::int64_t>::min())
          .error()
          .code,
      qcore::errors::kInvalidArgument);

  // Valid save followed by update must create .bak before replacing.
  ASSERT_TRUE(store.set_string("theme", "first").has_value());
  ASSERT_TRUE(store.save().has_value());
  ASSERT_TRUE(store.set_string("theme", "second").has_value());
  ASSERT_TRUE(store.save().has_value());
  const auto bak = std::filesystem::path(path_.string() + ".bak");
  ASSERT_TRUE(std::filesystem::exists(bak));
  EXPECT_NE(read_raw(bak).find("\"first\""), std::string::npos);
  EXPECT_NE(read_raw(path_).find("\"second\""), std::string::npos);
}

TEST_F(SettingsTest, WrongTypeFallsBack) {
  write_raw(path_, "{\"schema_version\":1,\"theme\":42}");
  auto loaded = qcore::storage::settings_store::load(path_);
  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(loaded.value().find_string("theme").value_or("green"), "green");
}

TEST_F(SettingsTest, CorruptMainRecoversFromBackup) {
  {
    auto loaded = qcore::storage::settings_store::load(path_);
    ASSERT_TRUE(loaded.has_value());
    auto store = std::move(loaded).take_value();
    ASSERT_TRUE(store.set_string("theme", "blue").has_value());
    ASSERT_TRUE(store.save().has_value());
    ASSERT_TRUE(store.set_string("theme", "red").has_value());
    ASSERT_TRUE(store.save().has_value());  // .bak now holds "blue"
  }
  write_raw(path_, "{corrupt");
  auto recovered = qcore::storage::settings_store::load(path_);
  ASSERT_TRUE(recovered.has_value()) << recovered.error().to_string();
  EXPECT_TRUE(recovered.value().recovered_from_backup());
  EXPECT_EQ(recovered.value().find_string("theme").value_or(""), "blue");
}

TEST_F(SettingsTest, CorruptMainAndBackupFailsClosed) {
  write_raw(path_, "{corrupt");
  write_raw(std::filesystem::path(path_.string() + ".bak"), "{also corrupt");
  auto loaded = qcore::storage::settings_store::load(path_);
  ASSERT_FALSE(loaded.has_value());
  EXPECT_EQ(loaded.error().code,
            qcore::storage::errors::kStorageSettingsInvalid);
}

TEST_F(SettingsTest, NewerSchemaRejected) {
  write_raw(path_, "{\"schema_version\":99}");
  auto loaded = qcore::storage::settings_store::load(path_, 1);
  ASSERT_FALSE(loaded.has_value());
  EXPECT_EQ(loaded.error().code,
            qcore::storage::errors::kStorageSchemaTooNew);
}

TEST_F(SettingsTest, NewerSchemaWithUnknownFieldsLeftUntouched) {
  const std::string original =
      "{\"schema_version\":99,\"future_field\":{\"nested\":\"x\"},"
      "\"theme\":\"dark\"}";
  write_raw(path_, original);
  auto loaded = qcore::storage::settings_store::load(path_, 1);
  ASSERT_FALSE(loaded.has_value());
  EXPECT_EQ(loaded.error().code,
            qcore::storage::errors::kStorageSchemaTooNew);
  EXPECT_EQ(read_raw(path_), original);
}

TEST_F(SettingsTest, NonObjectRootRejected) {
  write_raw(path_, "\"just a string\"");
  auto loaded = qcore::storage::settings_store::load(path_);
  EXPECT_FALSE(loaded.has_value());
}

TEST_F(SettingsTest, SecretFieldRoundTripOrUnsupported) {
  auto loaded = qcore::storage::settings_store::load(path_);
  ASSERT_TRUE(loaded.has_value());
  auto store = std::move(loaded).take_value();
  const std::string secret_text = "s3cr3t-token";
  auto secret = qcore::security::secret_buffer::from_bytes(
      {reinterpret_cast<const std::uint8_t*>(secret_text.data()),
       secret_text.size()});
  ASSERT_TRUE(secret.has_value());
  auto set = store.set_secret("api_token", secret.value());
#if defined(_WIN32)
  ASSERT_TRUE(set.has_value()) << set.error().to_string();
  ASSERT_TRUE(store.save().has_value());
  EXPECT_EQ(read_raw(path_).find(secret_text), std::string::npos);
  auto reloaded = qcore::storage::settings_store::load(path_);
  ASSERT_TRUE(reloaded.has_value());
  auto got = reloaded.value().get_secret("api_token");
  ASSERT_TRUE(got.has_value());
  EXPECT_EQ(std::string(got.value().bytes().begin(),
                        got.value().bytes().end()),
            secret_text);
#else
  ASSERT_FALSE(set.has_value());
  EXPECT_EQ(set.error().code, qcore::errors::kUnsupported);
#endif
}

TEST_F(SettingsTest, MissingSecretReportsNotFound) {
  auto loaded = qcore::storage::settings_store::load(path_);
  ASSERT_TRUE(loaded.has_value());
  auto got = loaded.value().get_secret("nope");
  ASSERT_FALSE(got.has_value());
  EXPECT_EQ(got.error().code, qcore::storage::errors::kStorageNotFound);
}

TEST_F(SettingsTest, ArabicValuesRoundTrip) {
  {
    auto loaded = qcore::storage::settings_store::load(path_);
    ASSERT_TRUE(loaded.has_value());
    auto store = std::move(loaded).take_value();
    ASSERT_TRUE(store.set_string("greeting", "أهلًا بالعالم").has_value());
    ASSERT_TRUE(store.save().has_value());
  }
  auto reloaded = qcore::storage::settings_store::load(path_);
  ASSERT_TRUE(reloaded.has_value());
  EXPECT_EQ(reloaded.value().find_string("greeting").value_or(""),
            "أهلًا بالعالم");
}

}  // namespace
