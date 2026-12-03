// Persistent rollback/revocation store tests (Phase 05 PR 4, D7):
// round-trip across instances, non-increasing rejection, corrupt file
// fail-closed, strict JSON, revocation timestamp monotonicity.
// DPAPI round-trips require Windows; POSIX covers first-run + corruption.
#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>

#include "qcore/error.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/storage/errors.hpp"
#include "qcore/storage/rollback_store.hpp"

#if defined(_WIN32)
#include "qcore/security/dpapi.hpp"
#endif

namespace {

using qcore::storage::persistent_rollback_guard;
namespace errors = qcore::storage::errors;
namespace security_errors = qcore::security::errors;

class RollbackStoreTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("qassimz-rollback-" +
            std::to_string(::testing::UnitTest::GetInstance()
                               ->current_test_info()
                               ->line()));
    std::filesystem::create_directories(dir_);
    path_ = dir_ / "rollback-state.qsec";
  }
  void TearDown() override { std::filesystem::remove_all(dir_); }

  std::filesystem::path dir_;
  std::filesystem::path path_;
};

TEST_F(RollbackStoreTest, MissingFileIsFirstRun) {
  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  auto guard = std::move(opened).take_value();
  ASSERT_TRUE(guard != nullptr);
  auto seen = guard->highest_seen("update");
  ASSERT_TRUE(seen.has_value());
  EXPECT_EQ(seen.value(), 0U);
  EXPECT_EQ(guard->last_revocation_check(), 0);
}

TEST_F(RollbackStoreTest, InvalidPayloadTypeIdRejected) {
  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_TRUE(opened.has_value());
  auto guard = std::move(opened).take_value();
  ASSERT_TRUE(guard != nullptr);
  EXPECT_FALSE(guard->highest_seen("has space").has_value());
  EXPECT_FALSE(guard->record_seen("", 1).has_value());
  EXPECT_EQ(guard->record_seen("bad/id", 1).error().code,
            qcore::errors::kInvalidArgument);
}

TEST_F(RollbackStoreTest, CorruptFileFailsClosed) {
  std::ofstream output(path_, std::ios::binary);
  output << "not a dpapi envelope at all";
  output.close();
  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code, errors::kStorageCorrupt);
  // The corrupt file must not have been reinitialized.
  std::ifstream input(path_, std::ios::binary);
  const std::string content((std::istreambuf_iterator<char>(input)),
                            std::istreambuf_iterator<char>());
  EXPECT_EQ(content, "not a dpapi envelope at all");
}

#if defined(_WIN32)

TEST_F(RollbackStoreTest, RoundTripAcrossInstances) {
  {
    auto opened = persistent_rollback_guard::open(path_);
    ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
    auto guard = std::move(opened).take_value();
  ASSERT_TRUE(guard != nullptr);
    ASSERT_TRUE(guard->record_seen("update", 5).has_value());
    ASSERT_TRUE(guard->record_seen("config", 2).has_value());
    ASSERT_TRUE(guard->record_revocation_check(1700000000).has_value());
  }
  auto reopened = persistent_rollback_guard::open(path_);
  ASSERT_TRUE(reopened.has_value()) << reopened.error().to_string();
  auto guard = std::move(reopened).take_value();
  auto update = guard->highest_seen("update");
  ASSERT_TRUE(update.has_value());
  EXPECT_EQ(update.value(), 5U);
  auto config = guard->highest_seen("config");
  ASSERT_TRUE(config.has_value());
  EXPECT_EQ(config.value(), 2U);
  EXPECT_EQ(guard->last_revocation_check(), 1700000000);
}

TEST_F(RollbackStoreTest, NonIncreasingVersionsRejected) {
  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_TRUE(opened.has_value());
  auto guard = std::move(opened).take_value();
  ASSERT_TRUE(guard != nullptr);
  ASSERT_TRUE(guard->record_seen("update", 5).has_value());
  auto equal = guard->record_seen("update", 5);
  ASSERT_FALSE(equal.has_value());
  EXPECT_EQ(equal.error().code, security_errors::kSecurityRollbackRejected);
  auto lower = guard->record_seen("update", 4);
  ASSERT_FALSE(lower.has_value());
  EXPECT_EQ(lower.error().code, security_errors::kSecurityRollbackRejected);
  auto seen = guard->highest_seen("update");
  ASSERT_TRUE(seen.has_value());
  EXPECT_EQ(seen.value(), 5U);
}

TEST_F(RollbackStoreTest, RevocationTimestampMonotonic) {
  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_TRUE(opened.has_value());
  auto guard = std::move(opened).take_value();
  ASSERT_TRUE(guard != nullptr);
  ASSERT_TRUE(guard->record_revocation_check(2000).has_value());
  auto older = guard->record_revocation_check(1999);
  ASSERT_FALSE(older.has_value());
  EXPECT_EQ(older.error().code, qcore::errors::kInvalidArgument);
  EXPECT_EQ(guard->last_revocation_check(), 2000);
  EXPECT_TRUE(guard->record_revocation_check(2000).has_value());
  EXPECT_FALSE(guard->record_revocation_check(-1).has_value());
}

TEST_F(RollbackStoreTest, UnknownJsonKeyRejected) {
  const std::string json =
      R"({"versions":{},"last_revocation_check":0,"surprise":1})";
  auto envelope = qcore::security::dpapi_protect(
      {reinterpret_cast<const std::uint8_t*>(json.data()), json.size()});
  ASSERT_TRUE(envelope.has_value()) << envelope.error().to_string();
  std::ofstream output(path_, std::ios::binary);
  output.write(reinterpret_cast<const char*>(envelope.value().data()),
               static_cast<std::streamsize>(envelope.value().size()));
  output.close();
  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code, errors::kStorageCorrupt);
}

TEST_F(RollbackStoreTest, TamperedEnvelopeFailsClosed) {
  {
    auto opened = persistent_rollback_guard::open(path_);
    ASSERT_TRUE(opened.has_value());
    auto guard = std::move(opened).take_value();
  ASSERT_TRUE(guard != nullptr);
    ASSERT_TRUE(guard->record_seen("update", 1).has_value());
  }
  std::ifstream input(path_, std::ios::binary);
  std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(input)),
                                  std::istreambuf_iterator<char>());
  input.close();
  ASSERT_GT(bytes.size(), 20U);
  bytes[bytes.size() - 1] ^= 0xFF;
  std::ofstream output(path_, std::ios::binary | std::ios::trunc);
  output.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  output.close();
  auto opened = persistent_rollback_guard::open(path_);
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code, errors::kStorageCorrupt);
}

#endif  // _WIN32

}  // namespace
