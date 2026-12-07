// Cache tests (Phase 05 PR 3): round trips, integrity verification,
// quota LRU eviction at day granularity, index rebuild, Arabic keys.
#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <string>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/storage/cache.hpp"
#include "qcore/storage/errors.hpp"

namespace {

using qcore::storage::cache;
using qcore::storage::cache_options;

std::span<const std::uint8_t> bytes_of(const std::string& text) {
  return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
}

std::string as_string(const std::vector<std::uint8_t>& data) {
  return {data.begin(), data.end()};
}

class CacheTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("qassimz-cache-" +
            std::to_string(::testing::UnitTest::GetInstance()
                               ->current_test_info()
                               ->line()));
    std::filesystem::create_directories(dir_);
  }
  void TearDown() override { std::filesystem::remove_all(dir_); }

  cache open_cache(cache_options options = {}) {
    if (options.quota_bytes == 256ULL * 1024ULL * 1024ULL) {
      options.quota_bytes = 1024;
    }
    if (options.current_day < 0) {
      options.current_day = 100;
    }
    auto opened = cache::open(dir_, options);
    EXPECT_TRUE(opened.has_value()) << opened.error().to_string();
    return std::move(opened).take_value();
  }

  std::filesystem::path dir_;
};

TEST_F(CacheTest, PutGetRoundTrip) {
  auto c = open_cache();
  ASSERT_TRUE(c.put("key-1", bytes_of("payload-one")).has_value());
  auto got = c.get("key-1");
  ASSERT_TRUE(got.has_value());
  EXPECT_EQ(as_string(got.value()), "payload-one");
  EXPECT_EQ(c.entry_count(), 1U);
  EXPECT_EQ(c.total_bytes(), 63U);  // F-22: 47 header + 5 key + 11 payload
}

TEST_F(CacheTest, MissReportsNotFound) {
  auto c = open_cache();
  auto got = c.get("absent");
  ASSERT_FALSE(got.has_value());
  EXPECT_EQ(got.error().code, qcore::storage::errors::kStorageNotFound);
}

TEST_F(CacheTest, OverwriteReplacesAndReaccounts) {
  auto c = open_cache();
  ASSERT_TRUE(c.put("k", bytes_of("12345")).has_value());
  ASSERT_TRUE(c.put("k", bytes_of("xy")).has_value());
  EXPECT_EQ(c.entry_count(), 1U);
  EXPECT_EQ(c.total_bytes(), 50U);  // F-22: 47 + 1 + 2
  auto got = c.get("k");
  ASSERT_TRUE(got.has_value());
  EXPECT_EQ(as_string(got.value()), "xy");
}

TEST_F(CacheTest, EntryLargerThanQuotaRejected) {
  auto c = open_cache(cache_options{4, 100});
  auto result = c.put("big", bytes_of("12345"));
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, qcore::storage::errors::kStorageDiskFull);
}

TEST_F(CacheTest, LruEvictionByDay) {
  auto c = open_cache(cache_options{120, 100});
  ASSERT_TRUE(c.put("old", bytes_of("aaaa")).has_value());    // day 100
  auto c2 = open_cache(cache_options{120, 101});
  ASSERT_TRUE(c2.put("mid", bytes_of("bbbb")).has_value());   // day 101
  auto c3 = open_cache(cache_options{120, 102});
  ASSERT_TRUE(c3.put("new", bytes_of("cccc")).has_value());   // day 102, evicts "old"
  EXPECT_EQ(c3.entry_count(), 2U);
  EXPECT_FALSE(c3.get("old").has_value());
  EXPECT_TRUE(c3.get("mid").has_value());
  EXPECT_TRUE(c3.get("new").has_value());
}

TEST_F(CacheTest, GetRefreshesAccessDay) {
  auto c = open_cache(cache_options{120, 100});
  ASSERT_TRUE(c.put("a", bytes_of("aaaa")).has_value());
  ASSERT_TRUE(c.put("b", bytes_of("bbbb")).has_value());
  auto c2 = open_cache(cache_options{120, 105});
  ASSERT_TRUE(c2.get("a").has_value());  // a refreshed to day 105
  ASSERT_TRUE(c2.put("c", bytes_of("cccc")).has_value());  // evicts b (day 100)
  EXPECT_TRUE(c2.get("a").has_value());
  EXPECT_FALSE(c2.get("b").has_value());
  EXPECT_TRUE(c2.get("c").has_value());
}

TEST_F(CacheTest, CacheSizeOverflowAndEvictionAccounting) {
  // STO-10: (1) Crafted payload_len that would wrap header_size + payload_len
  // back to bytes.size() must be rejected as corrupt, never accepted.
  {
    std::vector<std::uint8_t> bad;
    bad.insert(bad.end(), {'Q', 'C', 'A', 'C'});
    bad.push_back(1);
    bad.push_back(1);
    bad.push_back(0);
    bad.push_back('k');
    // header_size = 7 + 1 + 8 + 32 = 48. Total file size = 48.
    // Set payload_len = UINT64_MAX - 48 + 48 + 1 (overflow wraparound test)
    // and also UINT64_MAX - 0 (wraps header_size + payload_len to header_size - 1).
    const std::uint64_t wrapped_len = std::numeric_limits<std::uint64_t>::max();
    for (int i = 0; i < 8; ++i) {
      bad.push_back(
          static_cast<std::uint8_t>((wrapped_len >> (8 * i)) & 0xFFU));
    }
    bad.insert(bad.end(), 32, 0U);
    std::ofstream out(dir_ / "crafted.bin", std::ios::binary);
    out.write(reinterpret_cast<const char*>(bad.data()),
              static_cast<std::streamsize>(bad.size()));
  }
  auto reopened = open_cache(cache_options{110, 100});
  EXPECT_EQ(reopened.entry_count(), 0U);
  EXPECT_EQ(reopened.total_bytes(), 0U);
  EXPECT_FALSE(std::filesystem::exists(dir_ / "crafted.bin"));

  // (2) Misnamed duplicate .bin file must not inflate total_bytes_ or
  // entry_count() across reopen.
  ASSERT_TRUE(reopened.put("real", bytes_of("12345")).has_value());
  for (const auto& file : std::filesystem::directory_iterator(dir_)) {
    if (file.path().extension() == ".bin") {
      std::filesystem::copy_file(file.path(), dir_ / "spoofed-duplicate.bin");
      break;
    }
  }
  auto checked = open_cache(cache_options{110, 101});
  EXPECT_EQ(checked.entry_count(), 1U);
  EXPECT_EQ(checked.total_bytes(), 56U);  // F-22: 47 + 4 + 5
  EXPECT_FALSE(std::filesystem::exists(dir_ / "spoofed-duplicate.bin"));

  // (3) Eviction accounting stays exact after overwrite + eviction.
  ASSERT_TRUE(checked.put("second", bytes_of("abcdef")).has_value());  // evicts "real"
  EXPECT_EQ(checked.entry_count(), 1U);
  EXPECT_EQ(checked.total_bytes(), 59U);  // F-22: 47 + 6 + 6
}

TEST_F(CacheTest, CorruptEntryErasedAndReported) {
  auto c = open_cache();
  ASSERT_TRUE(c.put("victim", bytes_of("good-data")).has_value());
  for (const auto& file : std::filesystem::directory_iterator(dir_)) {
    if (file.path().extension() == ".bin") {
      std::fstream f(file.path(),
                     std::ios::binary | std::ios::in | std::ios::out);
      f.seekp(-1, std::ios::end);
      f.put('X');
    }
  }
  auto got = c.get("victim");
  ASSERT_FALSE(got.has_value());
  EXPECT_EQ(got.error().code, qcore::storage::errors::kStorageCorrupt);
  EXPECT_EQ(c.entry_count(), 0U);
  auto again = c.get("victim");
  ASSERT_FALSE(again.has_value());
  EXPECT_EQ(again.error().code, qcore::storage::errors::kStorageNotFound);
}

TEST_F(CacheTest, IndexRebuiltFromEntries) {
  {
    auto c = open_cache();
    ASSERT_TRUE(c.put("persist", bytes_of("data")).has_value());
  }
  std::filesystem::remove(dir_ / "index.json");
  auto reopened = open_cache();
  auto got = reopened.get("persist");
  ASSERT_TRUE(got.has_value());
  EXPECT_EQ(as_string(got.value()), "data");
}

TEST_F(CacheTest, CorruptEntryRemovedAtOpen) {
  {
    auto c = open_cache();
    ASSERT_TRUE(c.put("x", bytes_of("data")).has_value());
  }
  for (const auto& file : std::filesystem::directory_iterator(dir_)) {
    if (file.path().extension() == ".bin") {
      std::ofstream(file.path(), std::ios::binary) << "garbage";
    }
  }
  auto reopened = open_cache();
  EXPECT_EQ(reopened.entry_count(), 0U);
}

TEST_F(CacheTest, ArabicKeyRoundTrip) {
  auto c = open_cache();
  ASSERT_TRUE(c.put("مفتاح-عربي", bytes_of("قيمة")).has_value());
  auto got = c.get("مفتاح-عربي");
  ASSERT_TRUE(got.has_value());
  EXPECT_EQ(as_string(got.value()), "قيمة");
}

TEST_F(CacheTest, EraseAndClear) {
  auto c = open_cache();
  ASSERT_TRUE(c.put("a", bytes_of("1")).has_value());
  ASSERT_TRUE(c.put("b", bytes_of("2")).has_value());
  ASSERT_TRUE(c.erase("a").has_value());
  EXPECT_EQ(c.entry_count(), 1U);
  ASSERT_TRUE(c.clear().has_value());
  EXPECT_EQ(c.entry_count(), 0U);
  EXPECT_EQ(c.total_bytes(), 0U);
}

TEST_F(CacheTest, InvalidKeyRejected) {
  auto c = open_cache();
  EXPECT_FALSE(c.put("", bytes_of("x")).has_value());
}

TEST_F(CacheTest, RoutedReadsPreserveIndexDaysAndReportMissingBackingFile) {
  {
    auto c1 = open_cache(cache_options{112, 100});
    ASSERT_TRUE(c1.put("older", bytes_of("aaaa")).has_value());
    auto c2 = open_cache(cache_options{112, 110});
    ASSERT_TRUE(c2.put("newer", bytes_of("bbbb")).has_value());
  }
  // Reopen reads index.json and .bin entries through detail::io_backend:
  // persisted access days from index.json must still drive LRU eviction.
  auto reopened = open_cache(cache_options{112, 120});
  ASSERT_TRUE(reopened.put("third", bytes_of("cccc")).has_value());
  EXPECT_FALSE(reopened.get("older").has_value());
  auto newer = reopened.get("newer");
  ASSERT_TRUE(newer.has_value());
  EXPECT_EQ(as_string(newer.value()), "bbbb");

  // Removing a tracked .bin entry behind the cache's back must surface the
  // backend read failure cleanly rather than returning corrupt or empty data.
  for (const auto& file : std::filesystem::directory_iterator(dir_)) {
    if (file.path().extension() == ".bin") {
      std::filesystem::remove(file.path());
    }
  }
  auto missing = reopened.get("newer");
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code, qcore::storage::errors::kStorageIoFailed);
}
// F-22: quota charges header + key + payload. A long key with a
// tiny payload must count at its real on-disk size: it evicts
// at the accounted size, and an entry whose accounted size
// exceeds the quota is rejected even though its payload alone
// would fit.
TEST_F(CacheTest, F22_QuotaChargesHeaderAndKey) {
  auto c = open_cache(cache_options{200, 100});
  const std::string long_key(100, 'k');
  const std::string long_key2(100, 'm');
  // Accounted: 47 + 100 + 10 = 157 each; two cannot coexist.
  ASSERT_TRUE(c.put(long_key, bytes_of("0123456789")).has_value());
  EXPECT_EQ(c.total_bytes(), 157U);
  ASSERT_TRUE(c.put(long_key2, bytes_of("0123456789")).has_value());
  EXPECT_EQ(c.entry_count(), 1U);
  EXPECT_EQ(c.total_bytes(), 157U);
  EXPECT_FALSE(c.get(long_key).has_value());
  // Real file bytes on disk never exceed the quota either.
  std::uint64_t disk_bytes = 0;
  for (const auto& file : std::filesystem::directory_iterator(dir_)) {
    if (file.path().extension() == ".bin") {
      disk_bytes += std::filesystem::file_size(file.path());
    }
  }
  EXPECT_LE(disk_bytes, 200U);

  // Accounted 47 + 200 + 10 = 257 > 200: rejected, though the
  // 10-byte payload alone is far under the quota.
  const std::string huge_key(200, 'h');
  const auto rejected = c.put(huge_key, bytes_of("0123456789"));
  ASSERT_FALSE(rejected.has_value());
  EXPECT_EQ(rejected.error().code,
            qcore::storage::errors::kStorageDiskFull);
}

}  // namespace
