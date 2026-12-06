// Instance lock + recovery journal tests (Phase 05 PR 3).
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#if !defined(_WIN32)
#include <fcntl.h>
#endif

#include "io_backend.hpp"
#include "io_backend_fake.hpp"
#include "qcore/error.hpp"
#include "qcore/security/errors.hpp"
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

#if !defined(_WIN32)
TEST_F(LockJournalTest, InstanceLockRejectsReparsePoint) {
  // STO-08: instance_lock must refuse to follow symlinks / reparse points.
  const auto target = dir_ / "real.lock";
  std::ofstream(target, std::ios::binary) << "untouched";
  const auto link = dir_ / "instance.lock";
  std::filesystem::create_symlink(target, link);

  auto acquired = qcore::storage::instance_lock::acquire(link);
  ASSERT_FALSE(acquired.has_value());
  EXPECT_EQ(acquired.error().code,
            qcore::security::errors::kSecurityReparsePointRejected);

  // Target must remain untouched (no pid written into it).
  std::ifstream in(target, std::ios::binary);
  const std::string content{std::istreambuf_iterator<char>(in),
                            std::istreambuf_iterator<char>()};
  EXPECT_EQ(content, "untouched");
}
#endif

// F-21: every backend open mode refuses a symlink with
// kSecurityReparsePointRejected (previously only the lock file
// did). The link target must stay untouched.
TEST_F(LockJournalTest, F21_SymlinkRefusedByEveryOpenMode) {
  const auto target = dir_ / "real.bin";
  std::ofstream(target, std::ios::binary) << "untouched";
  const auto link = dir_ / "link.bin";
  std::error_code ec;
  std::filesystem::create_symlink(target, link, ec);
  ASSERT_FALSE(ec) << "could not create symlink: " << ec.message();

  auto& backend = qcore::storage::detail::default_io_backend();
  const auto expect_rejected = [](const auto& result) {
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().code,
              qcore::security::errors::kSecurityReparsePointRejected);
  };
  expect_rejected(backend.open_append(link));
  expect_rejected(backend.open_read_write(link));
  expect_rejected(backend.read_all(link));

  std::ifstream in(target, std::ios::binary);
  const std::string content{std::istreambuf_iterator<char>(in),
                            std::istreambuf_iterator<char>()};
  EXPECT_EQ(content, "untouched");
}

#if !defined(_WIN32)
// F-21: backend fds carry O_CLOEXEC, so a child process cannot
// inherit the journal fd across exec.
TEST_F(LockJournalTest, F21_BackendFdIsCloseOnExec) {
  const auto path = dir_ / "journal-cloexec.log";
  auto& backend = qcore::storage::detail::default_io_backend();
  auto opened = backend.open_append(path);
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  auto handle = std::move(opened).take_value();

  bool found = false;
  for (const auto& entry :
       std::filesystem::directory_iterator("/proc/self/fd")) {
    std::error_code ec;
    const auto target = std::filesystem::read_symlink(entry.path(), ec);
    if (!ec && target == path) {
      const int fd = std::stoi(entry.path().filename().string());
      const int flags = ::fcntl(fd, F_GETFD);
      ASSERT_NE(flags, -1);
      EXPECT_NE(flags & FD_CLOEXEC, 0)
          << "journal fd must be close-on-exec";
      found = true;
    }
  }
  EXPECT_TRUE(found) << "backend fd not found in /proc/self/fd";
}
#endif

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
  EXPECT_FALSE(journal.truncated());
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

TEST_F(LockJournalTest, TornTailTruncatedAndAppendStaysClean) {
  const auto path = dir_ / "journal.log";
  {
    auto opened = qcore::storage::recovery_journal::open(path);
    ASSERT_TRUE(opened.has_value());
    auto journal = std::move(opened).take_value();
    ASSERT_TRUE(journal.begin("op-one", "detail").has_value());
  }
  {
    // Simulate a crash mid-append: torn bytes after the complete line.
    std::ofstream out(path, std::ios::binary | std::ios::app);
    out << "v2|B|op-two|partial-det";
  }
  auto reopened = qcore::storage::recovery_journal::open(path);
  ASSERT_TRUE(reopened.has_value()) << reopened.error().to_string();
  auto journal = std::move(reopened).take_value();
  // STO-04: caller is notified that a torn tail was truncated.
  EXPECT_TRUE(journal.truncated());
  EXPECT_TRUE(journal.torn_tail());
  ASSERT_EQ(journal.pending().size(), 1U);
  EXPECT_EQ(journal.pending()[0].op, "op-one");
  // The regression: appending after a torn tail must not glue onto the
  // torn bytes (which silently swallowed the new record before).
  ASSERT_TRUE(journal.begin("op-three", "x").has_value());
  auto again = qcore::storage::recovery_journal::open(path);
  ASSERT_TRUE(again.has_value());
  EXPECT_FALSE(again.value().truncated());
  ASSERT_EQ(again.value().pending().size(), 2U);
  EXPECT_EQ(again.value().pending()[0].op, "op-one");
  EXPECT_EQ(again.value().pending()[0].detail, "detail");
  EXPECT_EQ(again.value().pending()[1].op, "op-three");
  EXPECT_EQ(again.value().pending()[1].detail, "x");
}

// F-11 (Order 49 Batch 5): the journal open read path goes through
// io_backend. A backend read fault must surface as kStorageIoFailed
// at open — before the fix, open_journal_with_backend read the file
// with std::ifstream directly, so the injected fault was invisible
// and the open succeeded.
TEST_F(LockJournalTest, F11_JournalOpenReadFailureSurfaces) {
  qcore::storage::tests::fake_io_backend fake;
  const auto path = dir_ / "journal.log";
  {
    auto opened =
        qcore::storage::detail::open_journal_with_backend(fake, path);
    ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
    auto journal = std::move(opened).take_value();
    ASSERT_TRUE(journal.begin("op-1", "seed").has_value());
  }
  fake.read_failure_code = qcore::storage::errors::kStorageIoFailed;
  auto reopened =
      qcore::storage::detail::open_journal_with_backend(fake, path);
  ASSERT_FALSE(reopened.has_value());
  EXPECT_EQ(reopened.error().code,
            qcore::storage::errors::kStorageIoFailed);
  EXPECT_GE(fake.read_calls, 1);
}

// F-11: journal content is read through the backend (counted), and
// the parsed pending ops match what was written.
TEST_F(LockJournalTest, F11_JournalOpenReadsThroughBackend) {
  qcore::storage::tests::fake_io_backend fake;
  const auto path = dir_ / "journal.log";
  {
    auto opened =
        qcore::storage::detail::open_journal_with_backend(fake, path);
    ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
    auto journal = std::move(opened).take_value();
    ASSERT_TRUE(journal.begin("op-1", "one").has_value());
    ASSERT_TRUE(journal.begin("op-2", "two").has_value());
  }
  const int reads_before = fake.read_calls;
  auto reopened =
      qcore::storage::detail::open_journal_with_backend(fake, path);
  ASSERT_TRUE(reopened.has_value()) << reopened.error().to_string();
  EXPECT_GT(fake.read_calls, reads_before);
  auto journal = std::move(reopened).take_value();
  ASSERT_EQ(journal.pending().size(), 2U);
  EXPECT_EQ(journal.pending()[0].op, "op-1");
  EXPECT_EQ(journal.pending()[1].op, "op-2");
}

TEST_F(LockJournalTest, JournalFailedAppendDoesNotCorruptNext) {
  // STO-01: a partial/failed append via io_backend_fake marks the journal
  // needing repair and safely reinitializes before the next append so the
  // subsequent record is never glued onto torn bytes.
  qcore::storage::tests::fake_io_backend fake;
  const auto path = dir_ / "journal.log";
  auto opened =
      qcore::storage::detail::open_journal_with_backend(fake, path);
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  auto journal = std::move(opened).take_value();

  ASSERT_TRUE(journal.begin("op-1", "good").has_value());
  fake.fail_write_after_bytes = 8;
  fake.write_failure_code = qcore::storage::errors::kStorageDiskFull;
  auto failed = journal.begin("op-2", "partial-write");
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, qcore::storage::errors::kStorageDiskFull);
  EXPECT_TRUE(journal.needs_repair());

  // Clear fault and issue the next append; journal must repair cleanly.
  fake.fail_write_after_bytes = -1;
  auto next = journal.begin("op-3", "after-failure");
  ASSERT_TRUE(next.has_value()) << next.error().to_string();
  EXPECT_FALSE(journal.needs_repair());

  auto reopened = qcore::storage::recovery_journal::open(path);
  ASSERT_TRUE(reopened.has_value()) << reopened.error().to_string();
  EXPECT_FALSE(reopened.value().truncated());
  ASSERT_EQ(reopened.value().pending().size(), 2U);
  EXPECT_EQ(reopened.value().pending()[0].op, "op-1");
  EXPECT_EQ(reopened.value().pending()[0].detail, "good");
  EXPECT_EQ(reopened.value().pending()[1].op, "op-3");
  EXPECT_EQ(reopened.value().pending()[1].detail, "after-failure");
}

TEST_F(LockJournalTest, JournalBadCrcQuarantinesAndRecovers) {
  // STO-04: bad CRC quarantines the corrupt file aside and reports
  // kStorageJournalCorrupt, allowing the next open() to recover cleanly.
  const auto path = dir_ / "journal.log";
  {
    auto opened = qcore::storage::recovery_journal::open(path);
    ASSERT_TRUE(opened.has_value());
    auto journal = std::move(opened).take_value();
    ASSERT_TRUE(journal.begin("op", "important-detail").has_value());
  }
  {
    std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
    f.seekp(12);
    f.put('X');
  }
  auto first_open = qcore::storage::recovery_journal::open(path);
  ASSERT_FALSE(first_open.has_value());
  EXPECT_EQ(first_open.error().code,
            qcore::storage::errors::kStorageJournalCorrupt);

  bool quarantine_found = false;
  for (const auto& entry : std::filesystem::directory_iterator(dir_)) {
    if (entry.path().filename().u8string().find(u8".corrupt") !=
        std::u8string::npos) {
      quarantine_found = true;
    }
  }
  EXPECT_TRUE(quarantine_found);

  // Subsequent open recovers cleanly with a fresh journal.
  auto recovered = qcore::storage::recovery_journal::open(path);
  ASSERT_TRUE(recovered.has_value()) << recovered.error().to_string();
  EXPECT_TRUE(recovered.value().pending().empty());
  auto journal = std::move(recovered).take_value();
  ASSERT_TRUE(journal.begin("fresh-op", "ok").has_value());
}

TEST_F(LockJournalTest, LegacyV1JournalRecoversAndUpgrades) {
  const auto path = dir_ / "journal.log";
  {
    std::ofstream out(path, std::ios::binary);
    out << "v1|B|old-op|legacy detail\n";
    out << "v1|B|done-op|x\n";
    out << "v1|C|done-op|\n";
  }
  auto opened = qcore::storage::recovery_journal::open(path);
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  auto journal = std::move(opened).take_value();
  ASSERT_EQ(journal.pending().size(), 1U);
  EXPECT_EQ(journal.pending()[0].op, "old-op");
  EXPECT_EQ(journal.pending()[0].detail, "legacy detail");
  ASSERT_TRUE(journal.begin("new-op", "y").has_value());
  std::ifstream in(path, std::ios::binary);
  const std::string text{std::istreambuf_iterator<char>(in),
                         std::istreambuf_iterator<char>()};
  EXPECT_EQ(text.find("v1|"), std::string::npos);
  auto again = qcore::storage::recovery_journal::open(path);
  ASSERT_TRUE(again.has_value());
  EXPECT_EQ(again.value().pending().size(), 2U);
}

TEST_F(LockJournalTest, LegacyV1FixturePreservesEveryPendingOp) {
  const auto path = dir_ / "journal.log";
  {
    std::ofstream out(path, std::ios::binary);
    out << "v1|B|op-pipe|a\\|b\n";
    out << "v1|B|op-backslash|c\\\\d\n";
    out << "v1|B|op-newline|e\\nf\n";
    out << "v1|B|op-done|x\n";
    out << "v1|C|op-done|\n";
    out << "v1|B|op-plain|plain detail\n";
  }
  std::vector<qcore::storage::journal_pending_op> expected;
  {
    auto opened = qcore::storage::recovery_journal::open(path);
    ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
    expected = opened.value().pending();
  }
  ASSERT_EQ(expected.size(), 4U);
  EXPECT_EQ(expected[0].op, "op-pipe");
  EXPECT_EQ(expected[0].detail, "a|b");
  EXPECT_EQ(expected[1].op, "op-backslash");
  EXPECT_EQ(expected[1].detail, "c\\d");
  EXPECT_EQ(expected[2].op, "op-newline");
  EXPECT_EQ(expected[2].detail, "e\nf");
  EXPECT_EQ(expected[3].op, "op-plain");
  EXPECT_EQ(expected[3].detail, "plain detail");
  auto reopened = qcore::storage::recovery_journal::open(path);
  ASSERT_TRUE(reopened.has_value());
  ASSERT_EQ(reopened.value().pending().size(), expected.size());
  for (std::size_t i = 0; i < expected.size(); ++i) {
    EXPECT_EQ(reopened.value().pending()[i].op, expected[i].op);
    EXPECT_EQ(reopened.value().pending()[i].detail, expected[i].detail);
  }
}

TEST_F(LockJournalTest, MixedFormatVersionsAreCorrupt) {
  const auto path = dir_ / "journal.log";
  {
    auto opened = qcore::storage::recovery_journal::open(path);
    ASSERT_TRUE(opened.has_value());
    auto journal = std::move(opened).take_value();
    ASSERT_TRUE(journal.begin("v2-op", "d").has_value());
    std::ofstream out(path, std::ios::binary | std::ios::app);
    out << "v1|B|v1-op|d\n";
  }
  auto opened = qcore::storage::recovery_journal::open(path);
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code,
            qcore::storage::errors::kStorageJournalCorrupt);
}

TEST_F(LockJournalTest, FlushOnAppendHandleSucceeds) {
  auto& backend = qcore::storage::detail::default_io_backend();
  const auto path = dir_ / "append-flush.bin";
  auto opened = backend.open_append(path);
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  auto handle = std::move(opened).take_value();
  const std::string payload = "durable?";
  auto written = backend.write_all(
      handle, {reinterpret_cast<const std::uint8_t*>(payload.data()),
               payload.size()});
  ASSERT_TRUE(written.has_value()) << written.error().to_string();
  auto flushed = backend.flush(handle);
  ASSERT_TRUE(flushed.has_value()) << flushed.error().to_string();
  ASSERT_TRUE(backend.close(handle).has_value());
}

TEST_F(LockJournalTest, BitFlipInDetailFailsCrc) {
  const auto path = dir_ / "journal.log";
  {
    auto opened = qcore::storage::recovery_journal::open(path);
    ASSERT_TRUE(opened.has_value());
    auto journal = std::move(opened).take_value();
    ASSERT_TRUE(journal.begin("op", "important-detail").has_value());
  }
  {
    std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
    f.seekp(12);
    f.put('X');
  }
  auto reopened = qcore::storage::recovery_journal::open(path);
  ASSERT_FALSE(reopened.has_value());
  EXPECT_EQ(reopened.error().code,
            qcore::storage::errors::kStorageJournalCorrupt);
}

TEST_F(LockJournalTest, CorruptCompleteLineFailsClosed) {
  const auto path = dir_ / "journal.log";
  {
    auto opened = qcore::storage::recovery_journal::open(path);
    ASSERT_TRUE(opened.has_value());
    auto journal = std::move(opened).take_value();
    ASSERT_TRUE(journal.begin("op-one", "detail").has_value());
    std::ofstream out(path, std::ios::binary | std::ios::app);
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
    auto opened = qcore::storage::recovery_journal::open(path);
    ASSERT_TRUE(opened.has_value());
    auto journal = std::move(opened).take_value();
    ASSERT_TRUE(journal.begin("real-op", "d").has_value());
    ASSERT_TRUE(journal.complete("real-op").has_value());
  }
  {
    std::ifstream in(path, std::ios::binary);
    std::string text{std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>()};
    const auto newline = text.find('\n');
    ASSERT_NE(newline, std::string::npos);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << text.substr(newline + 1);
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
  EXPECT_EQ(text.rfind("v2|B|pending-op|y|", 0), 0U);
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
