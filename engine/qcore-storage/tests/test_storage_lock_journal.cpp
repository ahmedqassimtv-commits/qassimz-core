// Instance lock + recovery journal tests (Phase 05 PR 3).
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "qcore/error.hpp"
#include "qcore/storage/errors.hpp"
#include "qcore/storage/instance_lock.hpp"
#include "qcore/storage/recovery_journal.hpp"

namespace {

class LockJournalTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("qassimz-lock-journal-" +
            std::to_string(::testing::UnitTest::GetInstance()
                               ->current_test_info()
                               ->line()));
    std::filesystem::create_directories(dir_);
  }
  void TearDown() override { std::filesystem::remove_all(dir_); }

  std::filesystem::path dir_;
};

TEST_F(LockJournalTest, SecondAcquireReportsAlreadyRunning) {
  const auto lock_file = dir_ / "instance.lock";
  auto first = qcore::storage::instance_lock::acquire(lock_file);
  ASSERT_TRUE(first.has_value()) << first.error().to_string();
  auto second = qcore::storage::instance_lock::acquire(lock_file);
  ASSERT_FALSE(second.has_value());
  EXPECT_EQ(second.error().code,
            qcore::storage::errors::kStorageAlreadyRunning);
}

TEST_F(LockJournalTest, ReleaseAllowsReacquire) {
  const auto lock_file = dir_ / "instance.lock";
  {
    auto first = qcore::storage::instance_lock::acquire(lock_file);
    ASSERT_TRUE(first.has_value());
  }
  auto second = qcore::storage::instance_lock::acquire(lock_file);
  EXPECT_TRUE(second.has_value());
}

TEST_F(LockJournalTest, MovedLockKeepsHolding) {
  const auto lock_file = dir_ / "instance.lock";
  auto first = qcore::storage::instance_lock::acquire(lock_file);
  ASSERT_TRUE(first.has_value());
  auto moved = std::move(first).take_value();
  EXPECT_TRUE(moved.held());
  auto second = qcore::storage::instance_lock::acquire(lock_file);
  ASSERT_FALSE(second.has_value());
  EXPECT_EQ(second.error().code,
            qcore::storage::errors::kStorageAlreadyRunning);
}

TEST_F(LockJournalTest, JournalRoundTripPending) {
  const auto path = dir_ / "journal.log";
  {
    auto opened = qcore::storage::recovery_journal::open(path);
    ASSERT_TRUE(opened.has_value());
    auto journal = std::move(opened).take_value();
    ASSERT_TRUE(journal.begin("settings-save", "key=theme").has_value());
    ASSERT_TRUE(journal.begin("cache-write", "entry=42").has_value());
    ASSERT_TRUE(journal.complete("settings-save").has_value());
  }
  auto reopened = qcore::storage::recovery_journal::open(path);
  ASSERT_TRUE(reopened.has_value());
  const auto& journal = reopened.value();
  ASSERT_EQ(journal.pending().size(), 1U);
  EXPECT_EQ(journal.pending()[0].op, "cache-write");
  EXPECT_EQ(journal.pending()[0].detail, "entry=42");
  EXPECT_FALSE(journal.torn_tail());
}

TEST_F(LockJournalTest, JournalDetailEscapingRoundTrips) {
  const auto path = dir_ / "journal.log";
  const std::string tricky = "a|b\\c\nd\re";
  {
    auto opened = qcore::storage::recovery_journal::open(path);
    ASSERT_TRUE(opened.has_value());
    auto journal = std::move(opened).take_value();
    ASSERT_TRUE(journal.begin("op", tricky).has_value());
  }
  auto reopened = qcore::storage::recovery_journal::open(path);
  ASSERT_TRUE(reopened.has_value());
  ASSERT_EQ(reopened.value().pending().size(), 1U);
  EXPECT_EQ(reopened.value().pending()[0].detail, tricky);
}

TEST_F(LockJournalTest, TornTailTolerated) {
  const auto path = dir_ / "journal.log";
  {
    std::ofstream out(path, std::ios::binary);
    out << "v1|B|op-one|detail\n";
    out << "v1|B|op-two|partial-det";  // crash mid-append: no newline
  }
  auto opened = qcore::storage::recovery_journal::open(path);
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  EXPECT_TRUE(opened.value().torn_tail());
  ASSERT_EQ(opened.value().pending().size(), 1U);
  EXPECT_EQ(opened.value().pending()[0].op, "op-one");
}

TEST_F(LockJournalTest, CorruptCompleteLineFailsClosed) {
  const auto path = dir_ / "journal.log";
  {
    std::ofstream out(path, std::ios::binary);
    out << "v1|B|op-one|detail\n";
    out << "garbage-line\n";
  }
  auto opened = qcore::storage::recovery_journal::open(path);
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code,
            qcore::storage::errors::kStorageJournalCorrupt);
}

TEST_F(LockJournalTest, CompletionWithoutBeginIsCorrupt) {
  const auto path = dir_ / "journal.log";
  {
    std::ofstream out(path, std::ios::binary);
    out << "v1|C|never-began|\n";
  }
  auto opened = qcore::storage::recovery_journal::open(path);
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code,
            qcore::storage::errors::kStorageJournalCorrupt);
}

TEST_F(LockJournalTest, CompleteUnknownOpRejected) {
  const auto path = dir_ / "journal.log";
  auto opened = qcore::storage::recovery_journal::open(path);
  ASSERT_TRUE(opened.has_value());
  auto journal = std::move(opened).take_value();
  auto result = journal.complete("nope");
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, qcore::errors::kInvalidArgument);
}

TEST_F(LockJournalTest, CompactKeepsOnlyPending) {
  const auto path = dir_ / "journal.log";
  {
    auto opened = qcore::storage::recovery_journal::open(path);
    ASSERT_TRUE(opened.has_value());
    auto journal = std::move(opened).take_value();
    ASSERT_TRUE(journal.begin("done-op", "x").has_value());
    ASSERT_TRUE(journal.complete("done-op").has_value());
    ASSERT_TRUE(journal.begin("pending-op", "y").has_value());
    ASSERT_TRUE(journal.compact().has_value());
  }
  auto reopened = qcore::storage::recovery_journal::open(path);
  ASSERT_TRUE(reopened.has_value());
  ASSERT_EQ(reopened.value().pending().size(), 1U);
  EXPECT_EQ(reopened.value().pending()[0].op, "pending-op");
  std::ifstream in(path, std::ios::binary);
  const std::string text{std::istreambuf_iterator<char>(in),
                         std::istreambuf_iterator<char>()};
  EXPECT_EQ(text, "v1|B|pending-op|y\n");
}

TEST_F(LockJournalTest, ArabicJournalPath) {
  const auto arabic_dir =
      dir_ / std::filesystem::path(std::u8string(u8"بيانات"));
  std::filesystem::create_directories(arabic_dir);
  auto opened =
      qcore::storage::recovery_journal::open(arabic_dir / "journal.log");
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  auto journal = std::move(opened).take_value();
  EXPECT_TRUE(journal.begin("op", "detail").has_value());
}

}  // namespace
