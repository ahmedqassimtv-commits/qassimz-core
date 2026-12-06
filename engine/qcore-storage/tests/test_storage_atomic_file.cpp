// Atomic file write tests (Phase 05 PR 3): happy path, deterministic
// fault injection through the I/O seam (partial write, disk full, sharing
// violations), orphan temp cleanup, and Arabic-path round trips.
#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <system_error>
#include <vector>

#include "io_backend.hpp"
#include "io_backend_fake.hpp"
#include "qcore/error.hpp"
#include "qcore/storage/atomic_file.hpp"
#include "qcore/storage/errors.hpp"

namespace {

using qcore::storage::atomic_write_options;
using qcore::storage::detail::cleanup_orphan_temps_with_backend;
using qcore::storage::detail::write_file_atomic_with_backend;
using qcore::storage::tests::fake_io_backend;

std::span<const std::uint8_t> bytes_of(const std::string& text) {
  return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
}

std::string read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::vector<std::filesystem::path> temp_files_in(
    const std::filesystem::path& dir) {
  std::vector<std::filesystem::path> out;
  for (const auto& entry : std::filesystem::directory_iterator(dir)) {
    if (entry.path().filename().u8string().find(u8".qtmp-") !=
        std::u8string::npos) {
      out.push_back(entry.path());
    }
  }
  return out;
}

class AtomicFileTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("qassimz-storage-test-" +
            std::to_string(::testing::UnitTest::GetInstance()
                               ->current_test_info()
                               ->line()));
    std::filesystem::create_directories(dir_);
  }
  void TearDown() override { std::filesystem::remove_all(dir_); }

  std::filesystem::path dir_;
  fake_io_backend fake_;
};

// F-14 (Order 49 Batch 5): the backoff doubling must not overflow
// signed int. first_backoff_ms = INT_MAX/2 + 1 with two sharing
// violations: the second sleep must clamp to max_backoff_ms
// (INT_MAX), never wrap negative. On the old code backoff * 2 is
// signed overflow — UBSan (linux-gcc-asan preset,
// -fno-sanitize-recover=all) aborts; without sanitizers the
// recorded sleep goes negative.
TEST_F(AtomicFileTest, F14_BackoffDoublingClampsWithoutOverflow) {
  const auto target = dir_ / "data.bin";
  fake_.replace_failure_code =
      qcore::storage::errors::kStorageSharingViolation;
  fake_.replace_failures_before_success = 2;
  qcore::storage::atomic_write_options options;
  options.max_replace_attempts = 3;
  options.first_backoff_ms = INT_MAX / 2 + 1;
  options.max_backoff_ms = INT_MAX;
  auto result =
      write_file_atomic_with_backend(fake_, target, bytes_of("x"), options);
  ASSERT_TRUE(result.has_value()) << result.error().to_string();
  EXPECT_EQ(fake_.sleeps_ms,
            (std::vector<int>{INT_MAX / 2 + 1, INT_MAX}));
}

TEST_F(AtomicFileTest, WritesNewFile) {
  const auto target = dir_ / "settings.json";
  auto result = write_file_atomic_with_backend(fake_, target,
                                               bytes_of("{\"a\":1}"), {});
  ASSERT_TRUE(result.has_value()) << result.error().to_string();
  EXPECT_EQ(read_file(target), "{\"a\":1}");
  EXPECT_TRUE(temp_files_in(dir_).empty());
}

TEST_F(AtomicFileTest, ReplacesExistingFile) {
  const auto target = dir_ / "data.bin";
  ASSERT_TRUE(write_file_atomic_with_backend(fake_, target, bytes_of("old"),
                                             {})
                  .has_value());
  auto result =
      write_file_atomic_with_backend(fake_, target, bytes_of("new-content"),
                                     {});
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(read_file(target), "new-content");
  EXPECT_TRUE(temp_files_in(dir_).empty());
}

TEST_F(AtomicFileTest, PartialWriteFailureKeepsOriginalAndCleansTemp) {
  const auto target = dir_ / "data.bin";
  ASSERT_TRUE(write_file_atomic_with_backend(fake_, target, bytes_of("old"),
                                             {})
                  .has_value());
  fake_.fail_write_after_bytes = 2;
  fake_.write_failure_code = qcore::storage::errors::kStorageDiskFull;
  auto result = write_file_atomic_with_backend(
      fake_, target, bytes_of("much longer new content"), {});
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, qcore::storage::errors::kStorageDiskFull);
  EXPECT_EQ(read_file(target), "old");
  EXPECT_TRUE(temp_files_in(dir_).empty());
}

TEST_F(AtomicFileTest, FlushFailureKeepsOriginal) {
  const auto target = dir_ / "data.bin";
  ASSERT_TRUE(write_file_atomic_with_backend(fake_, target, bytes_of("old"),
                                             {})
                  .has_value());
  fake_.flush_failure_code = qcore::storage::errors::kStorageIoFailed;
  auto result =
      write_file_atomic_with_backend(fake_, target, bytes_of("new"), {});
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(read_file(target), "old");
  EXPECT_TRUE(temp_files_in(dir_).empty());
}

TEST_F(AtomicFileTest, SharingViolationsRetryWithBackoffThenSucceed) {
  const auto target = dir_ / "data.bin";
  fake_.sharing_violations_before_success = 3;
  atomic_write_options options;
  options.max_replace_attempts = 5;
  options.first_backoff_ms = 10;
  options.max_backoff_ms = 40;
  auto result =
      write_file_atomic_with_backend(fake_, target, bytes_of("payload"),
                                     options);
  ASSERT_TRUE(result.has_value()) << result.error().to_string();
  EXPECT_EQ(fake_.replace_attempts, 4);
  EXPECT_EQ(fake_.sleeps_ms, (std::vector<int>{10, 20, 40}));
  EXPECT_EQ(read_file(target), "payload");
}

TEST_F(AtomicFileTest, AccessDeniedOnReplaceRetriesThenSucceeds) {
  // Defender surfaces AV holds as ERROR_ACCESS_DENIED (5) on
  // MoveFileExW, not 32 — the retry predicate in atomic_file treats
  // kStorageAccessDenied from replace as retryable within its tighter cap.
  const auto target = dir_ / "settings.json";
  fake_.replace_failure_code =
      qcore::storage::errors::kStorageAccessDenied;
  fake_.replace_failures_before_success = 2;
  auto result = write_file_atomic_with_backend(fake_, target, bytes_of("v1"), {});
  ASSERT_TRUE(result.has_value()) << result.error().to_string();
  EXPECT_EQ(fake_.replace_attempts, 3);
  EXPECT_EQ(read_file(target), "v1");
}

TEST_F(AtomicFileTest, AccessDeniedExhaustedReturnsOriginalError) {
  const auto target = dir_ / "settings.json";
  fake_.replace_failure_code =
      qcore::storage::errors::kStorageAccessDenied;
  fake_.replace_failures_before_success = 100;
  auto result = write_file_atomic_with_backend(fake_, target, bytes_of("v1"), {});
  ASSERT_FALSE(result.has_value());
  // The original access-denied error surfaces — a genuine ACL failure
  // must not be masked as a generic sharing exhaustion.
  EXPECT_EQ(result.error().code,
            qcore::storage::errors::kStorageAccessDenied);
  // STO-06: ACCESS_DENIED uses a tighter cap (default 3 attempts, sleeps
  // 25 and 50 ms) than sharing violations (10 attempts).
  EXPECT_EQ(fake_.replace_attempts, 3);
  EXPECT_EQ(fake_.sleeps_ms, (std::vector<int>{25, 50}));
}

TEST_F(AtomicFileTest, AtomicReplaceAccessDeniedBoundedRetries) {
  // STO-06: ACCESS_DENIED retries are capped strictly below
  // max_replace_attempts and respect custom max_access_denied_attempts.
  const auto target = dir_ / "acl-denied.json";
  fake_.replace_failure_code = qcore::storage::errors::kStorageAccessDenied;
  fake_.replace_failures_before_success = 100;
  atomic_write_options options;
  options.max_replace_attempts = 10;
  options.max_access_denied_attempts = 2;
  options.first_backoff_ms = 10;
  options.max_backoff_ms = 40;
  auto result =
      write_file_atomic_with_backend(fake_, target, bytes_of("payload"),
                                     options);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code,
            qcore::storage::errors::kStorageAccessDenied);
  EXPECT_EQ(fake_.replace_attempts, 2);
  EXPECT_EQ(fake_.sleeps_ms, (std::vector<int>{10}));
}

TEST_F(AtomicFileTest, SharingViolationsExhaustedKeepsOriginal) {
  const auto target = dir_ / "data.bin";
  ASSERT_TRUE(write_file_atomic_with_backend(fake_, target, bytes_of("old"),
                                             {})
                  .has_value());
  fake_.sharing_violations_before_success = 100;
  fake_.replace_attempts = 0;
  atomic_write_options options;
  options.max_replace_attempts = 3;
  auto result =
      write_file_atomic_with_backend(fake_, target, bytes_of("new"), options);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code,
            qcore::storage::errors::kStorageSharingViolation);
  EXPECT_EQ(fake_.replace_attempts, 3);
  EXPECT_EQ(read_file(target), "old");
  EXPECT_TRUE(temp_files_in(dir_).empty());
}

TEST_F(AtomicFileTest, NonSharingReplaceFailureDoesNotRetry) {
  const auto target = dir_ / "data.bin";
  fake_.replace_failure_code = qcore::storage::errors::kStorageIoFailed;
  auto result =
      write_file_atomic_with_backend(fake_, target, bytes_of("x"), {});
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(fake_.replace_attempts, 1);
  EXPECT_TRUE(fake_.sleeps_ms.empty());
}

TEST_F(AtomicFileTest, MissingParentDirectoryRejected) {
  const auto target = dir_ / "nope" / "data.bin";
  auto result =
      write_file_atomic_with_backend(fake_, target, bytes_of("x"), {});
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, qcore::errors::kInvalidArgument);
}

TEST_F(AtomicFileTest, InvalidOptionsRejected) {
  atomic_write_options options;
  options.max_replace_attempts = 0;
  auto result = write_file_atomic_with_backend(fake_, dir_ / "x.bin",
                                               bytes_of("x"), options);
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, qcore::errors::kInvalidArgument);
}

TEST_F(AtomicFileTest, CleanupRemovesOnlyOwnTemps) {
  const auto keep = dir_ / "keep.txt";
  const auto orphan = dir_ / "data.bin.qtmp-4242-7";
  const auto lookalike = dir_ / "qtmp-notes.txt";
  for (const auto& p : {keep, orphan, lookalike}) {
    std::ofstream(p) << "x";
  }
  auto result = cleanup_orphan_temps_with_backend(fake_, dir_);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(std::filesystem::exists(keep));
  EXPECT_FALSE(std::filesystem::exists(orphan));
  EXPECT_TRUE(std::filesystem::exists(lookalike));
}

TEST_F(AtomicFileTest, D36_LookalikeTempNameSurvivesSweep) {
  // D-36: a user file whose name merely contains ".qtmp-" is not a
  // temp this module created and must survive the startup sweep;
  // a real temp (exact .qtmp-<pid>-<counter> shape) must not.
  const auto lookalike = dir_ / "notes.qtmp-final.txt";
  const auto real_temp = dir_ / "settings.json.qtmp-4242-0";
  const auto trailing = dir_ / "data.bin.qtmp-4242-7.bak";
  for (const auto& p : {lookalike, real_temp, trailing}) {
    std::ofstream(p) << "x";
  }
  auto result = cleanup_orphan_temps_with_backend(fake_, dir_);
  ASSERT_TRUE(result.has_value());
  EXPECT_TRUE(std::filesystem::exists(lookalike));
  EXPECT_FALSE(std::filesystem::exists(real_temp));
  EXPECT_TRUE(std::filesystem::exists(trailing));
}

TEST_F(AtomicFileTest, D37_TempCollisionRetriesWithFreshName) {
  // D-37: the first generated temp name is occupied by a stale
  // temp; the write must retry under a fresh name and succeed
  // instead of failing.
  fake_.create_new_collisions = 2;
  const auto target = dir_ / "data.bin";
  auto result = write_file_atomic_with_backend(
      fake_, target, bytes_of("payload"), atomic_write_options{});
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(read_file(target), "payload");
}

TEST_F(AtomicFileTest, D37_VirtualCollisionRetriesThroughBackend) {
  // F-04: the colliding temp exists only in the backend's own
  // storage (never on the real filesystem). The retry must consult
  // backend.exists(); a std::filesystem::exists check sees nothing
  // and fails the write on the first attempt.
  fake_.virtual_collisions = 2;
  const auto target = dir_ / "data.bin";
  auto result = write_file_atomic_with_backend(
      fake_, target, bytes_of("payload"), atomic_write_options{});
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(read_file(target), "payload");
  EXPECT_EQ(fake_.virtual_files.size(), 2U);
}

TEST_F(AtomicFileTest, D38_ParentStatFailureClassifiedFromEc) {
  // D-38: when stat'ing the parent fails (here ENOTDIR on POSIX /
  // ERROR_PATH_NOT_FOUND under a regular file on Windows), the error
  // must be classified as kStorageIoFailed, not misreported as
  // "parent directory does not exist" with kInvalidArgument.
  const auto blocker = dir_ / "blocker";
  std::ofstream(blocker) << "x";
  const auto target = blocker / "sub" / "data.bin";
  auto result = write_file_atomic_with_backend(
      fake_, target, bytes_of("payload"), atomic_write_options{});
  ASSERT_FALSE(result.has_value());
  EXPECT_NE(result.error().code, qcore::errors::kInvalidArgument);
  EXPECT_EQ(result.error().code, qcore::storage::errors::kStorageIoFailed);
}

TEST_F(AtomicFileTest, D38_ParentRegularFileReturnsIoFailed) {
  // D-38: when the direct parent itself is a regular file (<file>/x),
  // is_directory(parent) returns false with no error on both platforms.
  // That path must report kStorageIoFailed ("exists but is not a
  // directory"), not kInvalidArgument ("does not exist").
  const auto blocker = dir_ / "parent-is-file";
  std::ofstream(blocker) << "x";
  const auto target = blocker / "data.bin";
  auto result = write_file_atomic_with_backend(
      fake_, target, bytes_of("payload"), atomic_write_options{});
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, qcore::storage::errors::kStorageIoFailed);
  EXPECT_NE(result.error().message.find("not a directory"), std::string::npos)
      << result.error().message;
}

TEST(AtomicFileClassify, D38_ClassifyParentStatErrorSyntheticCodes) {
  // D-38: pin the full parent-stat classification table with synthetic
  // error codes (no filesystem involved), deterministic on all platforms.
  using qcore::storage::detail::classify_parent_stat_error;
  namespace se = qcore::storage::errors;

  EXPECT_EQ(classify_parent_stat_error(
                std::make_error_code(std::errc::permission_denied), false,
                false),
            se::kStorageAccessDenied);
  EXPECT_EQ(classify_parent_stat_error(
                std::make_error_code(std::errc::not_a_directory), false, false),
            se::kStorageIoFailed);
  EXPECT_EQ(classify_parent_stat_error(
                std::make_error_code(std::errc::no_such_file_or_directory),
                false, false),
            qcore::errors::kInvalidArgument);
  EXPECT_EQ(classify_parent_stat_error(
                std::make_error_code(std::errc::no_such_file_or_directory),
                false, true),
            se::kStorageIoFailed);
  EXPECT_EQ(classify_parent_stat_error(
                std::make_error_code(std::errc::io_error), false, false),
            se::kStorageIoFailed);
  EXPECT_EQ(classify_parent_stat_error(std::error_code{}, false, false),
            se::kStorageIoFailed);
  EXPECT_EQ(classify_parent_stat_error(std::error_code{}, true, false),
            qcore::errors::kOk);
}

TEST_F(AtomicFileTest, CleanupContinuesPastOneFailure) {
  const auto orphan_a = dir_ / "a.bin.qtmp-1-1";
  const auto orphan_b = dir_ / "b.bin.qtmp-1-2";
  for (const auto& p : {orphan_a, orphan_b}) {
    std::ofstream(p) << "x";
  }
  fake_.fail_remove_for = orphan_a;
  auto result = cleanup_orphan_temps_with_backend(fake_, dir_);
  EXPECT_FALSE(result.has_value());  // first failure reported...
  EXPECT_TRUE(std::filesystem::exists(orphan_a));
  EXPECT_FALSE(std::filesystem::exists(orphan_b));  // ...but the sweep continued
}

TEST_F(AtomicFileTest, CleanupMissingDirectoryIsNotAnError) {
  auto result = cleanup_orphan_temps_with_backend(fake_, dir_ / "missing");
  EXPECT_TRUE(result.has_value());
}

TEST_F(AtomicFileTest, ListFilesPropagatesError) {
  // STO-02: list_files must propagate errors (e.g., regular file or path
  // beneath a regular file) instead of silently returning an empty list.
  const auto regular_file = dir_ / "not-a-directory.txt";
  std::ofstream(regular_file) << "x";
  auto on_file =
      qcore::storage::detail::default_io_backend().list_files(regular_file);
  ASSERT_FALSE(on_file.has_value());
  EXPECT_EQ(on_file.error().code, qcore::storage::errors::kStorageIoFailed);

  auto under_file = qcore::storage::detail::default_io_backend().list_files(
      regular_file / "child");
  ASSERT_FALSE(under_file.has_value());
  EXPECT_EQ(under_file.error().code, qcore::storage::errors::kStorageIoFailed);
}

TEST_F(AtomicFileTest, WriteAllZeroBytesReturnsError) {
  // STO-05: 0 bytes written while bytes remain must fail immediately with
  // kStorageIoFailed rather than looping forever.
  int calls = 0;
  auto result = qcore::storage::detail::write_all_loop(
      bytes_of("payload"), "storage.test",
      [&calls](std::span<const std::uint8_t>) -> qcore::result<std::size_t> {
        ++calls;
        return qcore::result<std::size_t>::ok(0U);
      });
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, qcore::storage::errors::kStorageIoFailed);
  EXPECT_EQ(calls, 1);
}

TEST_F(AtomicFileTest, ArabicPathRoundTrip) {
  const std::filesystem::path arabic_dir =
      dir_ / std::filesystem::path(std::u8string(u8"مجلد-الإعدادات"));
  std::filesystem::create_directories(arabic_dir);
  const auto target = arabic_dir / std::filesystem::path(
                                       std::u8string(u8"الإعدادات.json"));
  auto result = write_file_atomic_with_backend(
      fake_, target, bytes_of("{\"lang\":\"ar\"}"), {});
  ASSERT_TRUE(result.has_value()) << result.error().to_string();
  EXPECT_EQ(read_file(target), "{\"lang\":\"ar\"}");
  EXPECT_TRUE(temp_files_in(arabic_dir).empty());
}

TEST_F(AtomicFileTest, AtomicFileArabicFilenameRoundTrip) {
  // STO-07: round-trip write AND orphan temp cleanup on Arabic filenames
  // without narrow filename().string() conversions.
  const std::filesystem::path arabic_dir =
      dir_ / std::filesystem::path(std::u8string(u8"مجلد-النسخ"));
  std::filesystem::create_directories(arabic_dir);
  const auto target = arabic_dir / std::filesystem::path(
                                       std::u8string(u8"بيانات-المستخدم.json"));
  const auto orphan =
      arabic_dir /
      std::filesystem::path(std::u8string(u8"بيانات-المستخدم.json.qtmp-4242-9"));
  std::ofstream(orphan, std::ios::binary) << "stale-temp";

  auto wrote = qcore::storage::write_file_atomic(
      target, bytes_of("{\"name\":\"قاسم\"}"));
  ASSERT_TRUE(wrote.has_value()) << wrote.error().to_string();
  EXPECT_EQ(read_file(target), "{\"name\":\"قاسم\"}");

  auto cleaned = qcore::storage::cleanup_orphan_temps(arabic_dir);
  ASSERT_TRUE(cleaned.has_value()) << cleaned.error().to_string();
  EXPECT_TRUE(std::filesystem::exists(target));
  EXPECT_FALSE(std::filesystem::exists(orphan));
}

TEST_F(AtomicFileTest, EmptyPayloadWritesEmptyFile) {
  const auto target = dir_ / "empty.bin";
  auto result = write_file_atomic_with_backend(
      fake_, target, std::span<const std::uint8_t>{}, {});
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(read_file(target), "");
}

}  // namespace
