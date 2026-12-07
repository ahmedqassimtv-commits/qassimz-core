// qcore::storage::cache — quota-bounded, integrity-checked disk cache
// (Phase 05 PR 3).
//
// Entries live as individual files named by the SHA-256 of their key;
// each entry carries a header (magic, key, payload length, payload
// SHA-256) so corruption is detected on read: a corrupt entry is erased
// and reported as kStorageCorrupt (the caller refetches — cache data is
// disposable by design). Eviction is LRU at 1-day granularity (pinned):
// after a put, entries with the oldest last-access day are evicted until
// the total size fits the quota. The index (key -> size/day) persists in
// index.json via atomic writes and is rebuilt from entry headers when
// missing or corrupt.
//
// Pure C++20 public header.
#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "qcore/result.hpp"

namespace qcore::storage {

struct cache_options {
  std::uint64_t quota_bytes = 256ULL * 1024ULL * 1024ULL;
  // Day counter for LRU (days since epoch). -1 = real clock. Tests pin it
  // to control eviction order deterministically.
  std::int64_t current_day = -1;
};

class cache {
 public:
  // Opens (creating if absent) the cache in `directory`. The caller
  // secures the directory first (qcore::security::secure_data_directory).
  static qcore::result<cache> open(const std::filesystem::path& directory,
                                   cache_options options = {});

  ~cache() = default;

  cache(const cache&) = delete;
  cache& operator=(const cache&) = delete;
  cache(cache&&) noexcept = default;
  cache& operator=(cache&&) noexcept = default;

  // Stores `data` under `key` (atomic write), then evicts LRU entries
  // until the quota fits. An entry larger than the quota is rejected
  // with kStorageDiskFull.
  qcore::result<void> put(const std::string& key,
                          std::span<const std::uint8_t> data);
  // Returns the payload for `key`, refreshing its access day.
  // kStorageNotFound when absent; kStorageCorrupt (entry erased) when
  // the stored bytes fail integrity verification.
  qcore::result<std::vector<std::uint8_t>> get(const std::string& key);
  qcore::result<void> erase(const std::string& key);
  qcore::result<void> clear();

  std::uint64_t total_bytes() const noexcept { return total_bytes_; }
  std::size_t entry_count() const noexcept { return entries_.size(); }
  // Failed index.json writes since open. Non-zero means LRU recency
  // may be stale across restarts (eviction degrades toward arbitrary
  // order) — observable degradation, acceptable for a cache.
  std::uint64_t index_write_failures() const noexcept {
    return index_write_failures_;
  }

 private:
  struct entry_info {
    std::uint64_t size = 0;  // on-disk entry bytes (header + key + payload)
    std::int64_t last_day = 0;
  };

  cache(std::filesystem::path directory, cache_options options);

  std::int64_t today() const;
  qcore::result<std::filesystem::path> entry_path(const std::string& key) const;
  qcore::result<void> save_index();
  qcore::result<void> evict_to_quota(const std::string& protected_key);

  std::filesystem::path directory_;
  cache_options options_;
  std::vector<std::pair<std::string, entry_info>> entries_;
  std::uint64_t total_bytes_ = 0;
  std::uint64_t index_write_failures_ = 0;
};

}  // namespace qcore::storage
