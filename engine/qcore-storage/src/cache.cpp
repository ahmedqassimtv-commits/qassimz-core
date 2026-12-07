// qcore::storage::cache implementation (Phase 05 PR 3).
#include "qcore/storage/cache.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <string_view>
#include <system_error>

#include "io_backend.hpp"
#include "qcore/error.hpp"
#include "qcore/json/json.hpp"
#include "qcore/security/crypto.hpp"
#include "qcore/storage/atomic_file.hpp"
#include "qcore/storage/errors.hpp"

namespace qcore::storage {
namespace {

qcore::error cache_error(int code, const std::string& message) {
  return qcore::error{code, message, "storage.cache"};
}

// Entry format: magic "QCAC" | version u8=1 | key_len u16 LE | key |
// payload_len u64 LE | sha256(payload) 32B | payload.
constexpr std::size_t kEntryFixedHeader = 4 + 1 + 2 + 8 + 32;
constexpr std::size_t kMaxKeyBytes = 512;

// F-22: quota accounting charges full on-disk entry size (fixed header +
// key + payload) so small payloads with long keys cannot exceed quota.
std::optional<std::uint64_t> accounted_entry_size(std::string_view key,
                                                  std::size_t payload_bytes) {
  if (key.empty() || key.size() > kMaxKeyBytes) {
    return std::nullopt;
  }
  const std::uint64_t overhead =
      static_cast<std::uint64_t>(kEntryFixedHeader) +
      static_cast<std::uint64_t>(key.size());
  const auto payload = static_cast<std::uint64_t>(payload_bytes);
  if (payload > std::numeric_limits<std::uint64_t>::max() - overhead) {
    return std::nullopt;
  }
  return overhead + payload;
}

void append_u16(std::vector<std::uint8_t>& out, std::uint16_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
}

void append_u64(std::vector<std::uint8_t>& out, std::uint64_t v) {
  for (int i = 0; i < 8; ++i) {
    out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFFU));
  }
}

std::uint16_t read_u16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(p[0] |
                                    (static_cast<std::uint16_t>(p[1]) << 8U));
}

std::uint64_t read_u64(const std::uint8_t* p) {
  std::uint64_t v = 0;
  for (int i = 0; i < 8; ++i) {
    v |= static_cast<std::uint64_t>(p[i]) << (8 * i);
  }
  return v;
}

std::string to_hex(std::span<const std::uint8_t> data) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(data.size() * 2);
  for (const std::uint8_t byte : data) {
    out.push_back(kHex[byte >> 4U]);
    out.push_back(kHex[byte & 0xFU]);
  }
  return out;
}

qcore::result<std::vector<std::uint8_t>> read_file_bytes(
    const std::filesystem::path& path) {
  return detail::default_io_backend().read_all(path);
}

struct parsed_entry {
  std::string key;
  std::vector<std::uint8_t> payload;
};

qcore::result<parsed_entry> parse_entry(std::span<const std::uint8_t> bytes) {
  auto corrupt = [](const char* why) {
    return qcore::result<parsed_entry>::err(
        cache_error(errors::kStorageCorrupt, why));
  };
  if (bytes.size() < kEntryFixedHeader) {
    return corrupt("cache entry truncated");
  }
  if (std::memcmp(bytes.data(), "QCAC", 4) != 0 || bytes[4] != 1) {
    return corrupt("cache entry header invalid");
  }
  const std::uint16_t key_len = read_u16(bytes.data() + 5);
  if (key_len == 0U || key_len > kMaxKeyBytes) {
    return corrupt("cache entry key length invalid");
  }
  const std::size_t header_size =
      std::size_t{7} + static_cast<std::size_t>(key_len) + std::size_t{8} +
      std::size_t{32};
  if (bytes.size() < header_size) {
    return corrupt("cache entry truncated");
  }
  const std::uint64_t payload_len = read_u64(bytes.data() + 7 + key_len);
  // Overflow-safe check (STO-10): subtract header_size from bytes.size()
  // instead of computing header_size + payload_len.
  const std::size_t remaining = bytes.size() - header_size;
  if (payload_len > static_cast<std::uint64_t>(remaining) ||
      static_cast<std::size_t>(payload_len) != remaining) {
    return corrupt("cache entry length mismatch");
  }
  parsed_entry out;
  out.key.assign(reinterpret_cast<const char*>(bytes.data() + 7), key_len);
  out.payload.assign(bytes.begin() + static_cast<std::ptrdiff_t>(header_size),
                     bytes.end());
  auto digest = qcore::security::sha256(out.payload);
  if (!digest.has_value()) {
    return qcore::result<parsed_entry>::err(digest.error());
  }
  const std::uint8_t* stored = bytes.data() + 7 + key_len + 8;
  if (!qcore::security::constant_time_equal(
          {stored, qcore::security::kSha256DigestBytes}, digest.value())) {
    return corrupt("cache entry hash mismatch");
  }
  return qcore::result<parsed_entry>::ok(std::move(out));
}

bool remove_entry_file(const std::filesystem::path& path,
                       std::error_code& out_ec) {
  out_ec.clear();
  (void)std::filesystem::remove(path, out_ec);
  if (!out_ec) {
    return true;
  }
  std::error_code exists_ec;
  return !std::filesystem::exists(path, exists_ec) && !exists_ec;
}

}  // namespace

cache::cache(std::filesystem::path directory, cache_options options)
    : directory_(std::move(directory)), options_(options) {}

std::int64_t cache::today() const {
  if (options_.current_day >= 0) {
    return options_.current_day;
  }
  const auto days = std::chrono::duration_cast<std::chrono::days>(
      std::chrono::system_clock::now().time_since_epoch());
  return days.count();
}

qcore::result<std::filesystem::path> cache::entry_path(
    const std::string& key) const {
  auto digest = qcore::security::sha256(
      {reinterpret_cast<const std::uint8_t*>(key.data()), key.size()});
  if (!digest.has_value()) {
    return qcore::result<std::filesystem::path>::err(digest.error());
  }
  return qcore::result<std::filesystem::path>::ok(
      directory_ / (to_hex(digest.value()) + ".bin"));
}

qcore::result<cache> cache::open(const std::filesystem::path& directory,
                                 cache_options options) {
  if (options.quota_bytes == 0) {
    return qcore::result<cache>::err(cache_error(
        qcore::errors::kInvalidArgument, "cache quota must be positive"));
  }
  std::error_code ec;
  std::filesystem::create_directories(directory, ec);
  if (!std::filesystem::is_directory(directory, ec)) {
    return qcore::result<cache>::err(cache_error(
        errors::kStorageIoFailed, "cannot create cache directory"));
  }
  (void)cleanup_orphan_temps(directory);
  cache opened(directory, options);

  // Rebuild the index from entry headers (authoritative), then overlay
  // persisted access days when the index file is readable.
  std::vector<std::pair<std::string, std::int64_t>> saved_days;
  const std::filesystem::path index_file = directory / "index.json";
  auto& backend = detail::default_io_backend();
  const auto index_present = backend.exists(index_file);
  if (index_present.has_value() && index_present.value()) {
    auto index_bytes = backend.read_all(index_file);
    if (index_bytes.has_value()) {
      const std::string index_text(
          reinterpret_cast<const char*>(index_bytes.value().data()),
          index_bytes.value().size());
      auto parsed = qcore::json::parse(index_text);
      if (parsed.has_value() && parsed.value().is_object()) {
        const qcore::json::value* entries = parsed.value().find("entries");
        if (entries != nullptr && entries->is_object()) {
          constexpr double kMaxSafeDay = 9007199254740991.0;
          for (const auto& member : entries->as_object()) {
            if (member.second.is_number()) {
              const double d = member.second.as_number();
              if (std::isfinite(d) && std::trunc(d) == d && d >= 0.0 &&
                  d <= kMaxSafeDay) {
                saved_days.emplace_back(member.first,
                                        static_cast<std::int64_t>(d));
              }
            }
          }
        }
      }
    }
  }
  std::filesystem::directory_iterator it(directory, ec);
  if (ec) {
    return qcore::result<cache>::err(cache_error(
        errors::kStorageIoFailed, "cannot list cache directory"));
  }
  auto handle_unusable_file =
      [&](const std::filesystem::path& bad_path) -> qcore::result<void> {
    std::error_code rm_ec;
    if (remove_entry_file(bad_path, rm_ec)) {
      return qcore::result<void>::ok();
    }
    // File could not be removed: account its on-disk bytes in total_bytes_
    // so the cache quota still bounds real disk usage.
    std::error_code size_ec;
    const std::uintmax_t on_disk = std::filesystem::file_size(bad_path, size_ec);
    if (!size_ec && on_disk > 0) {
      const auto bytes_u64 = static_cast<std::uint64_t>(on_disk);
      if (opened.total_bytes_ >
          std::numeric_limits<std::uint64_t>::max() - bytes_u64) {
        return qcore::result<void>::err(cache_error(
            errors::kStorageCorrupt, "cache total size overflow"));
      }
      opened.total_bytes_ += bytes_u64;
    }
    return qcore::result<void>::ok();
  };
  const std::filesystem::directory_iterator end;
  for (; !ec && it != end; it.increment(ec)) {
    const std::filesystem::path file_path = it->path();
    if (file_path.extension() != ".bin") {
      continue;
    }
    auto bytes = read_file_bytes(file_path);
    if (!bytes.has_value()) {
      auto handled = handle_unusable_file(file_path);
      if (!handled.has_value()) {
        return qcore::result<cache>::err(handled.error());
      }
      continue;
    }
    auto entry = parse_entry(bytes.value());
    if (!entry.has_value()) {
      auto handled = handle_unusable_file(file_path);
      if (!handled.has_value()) {
        return qcore::result<cache>::err(handled.error());
      }
      continue;
    }
    // Reject spoofed/misnamed .bin files whose filename does not match the
    // canonical sha256(key).bin path, preventing duplicate key accounting
    // (STO-10).
    auto expected_path = opened.entry_path(entry.value().key);
    if (!expected_path.has_value()) {
      return qcore::result<cache>::err(expected_path.error());
    }
    if (file_path.filename() != expected_path.value().filename()) {
      auto handled = handle_unusable_file(file_path);
      if (!handled.has_value()) {
        return qcore::result<cache>::err(handled.error());
      }
      continue;
    }
    bool duplicate = false;
    for (const auto& existing : opened.entries_) {
      if (existing.first == entry.value().key) {
        duplicate = true;
        break;
      }
    }
    if (duplicate) {
      continue;
    }
    std::int64_t day = opened.today();
    for (const auto& saved : saved_days) {
      if (saved.first == entry.value().key) {
        day = saved.second;
        break;
      }
    }
    const auto entry_bytes =
        accounted_entry_size(entry.value().key, entry.value().payload.size());
    if (!entry_bytes.has_value()) {
      return qcore::result<cache>::err(cache_error(
          errors::kStorageCorrupt, "cache entry size overflow"));
    }
    const std::uint64_t accounted = entry_bytes.value();
    if (opened.total_bytes_ >
        std::numeric_limits<std::uint64_t>::max() - accounted) {
      return qcore::result<cache>::err(cache_error(
          errors::kStorageCorrupt, "cache total size overflow"));
    }
    opened.total_bytes_ += accounted;
    opened.entries_.emplace_back(entry.value().key, entry_info{accounted, day});
  }
  if (ec) {
    return qcore::result<cache>::err(cache_error(
        errors::kStorageIoFailed,
        "failed listing cache directory: " + ec.message()));
  }
  auto evicted = opened.evict_to_quota("");
  if (!evicted.has_value()) {
    return qcore::result<cache>::err(evicted.error());
  }
  return qcore::result<cache>::ok(std::move(opened));
}

qcore::result<void> cache::save_index() {
  qcore::json::value::object_type entries;
  for (const auto& entry : entries_) {
    entries.emplace_back(
        entry.first,
        qcore::json::value::integer(entry.second.last_day));
  }
  qcore::json::value::object_type root;
  root.emplace_back("entries", qcore::json::value::object(std::move(entries)));
  const std::string text =
      qcore::json::value::object(std::move(root)).to_string();
  auto written = write_file_atomic(
      directory_ / "index.json",
      {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()});
  if (!written.has_value()) {
    ++index_write_failures_;
  }
  return written;
}

qcore::result<void> cache::evict_to_quota(const std::string& protected_key) {
  while (total_bytes_ > options_.quota_bytes) {
    // LRU victim: smallest last_day; tie-break largest size; never the
    // entry just written.
    auto victim = entries_.end();
    for (auto it = entries_.begin(); it != entries_.end(); ++it) {
      if (it->first == protected_key) {
        continue;
      }
      if (victim == entries_.end() ||
          it->second.last_day < victim->second.last_day ||
          (it->second.last_day == victim->second.last_day &&
           it->second.size > victim->second.size)) {
        victim = it;
      }
    }
    if (victim == entries_.end()) {
      break;
    }
    auto victim_path = entry_path(victim->first);
    if (!victim_path.has_value()) {
      return qcore::result<void>::err(victim_path.error());
    }
    std::error_code ec;
    if (!remove_entry_file(victim_path.value(), ec)) {
      return qcore::result<void>::err(cache_error(
          errors::kStorageIoFailed,
          "failed to remove evicted cache entry: " + ec.message()));
    }
    const std::uint64_t victim_bytes =
        static_cast<std::uint64_t>(victim->second.size);
    total_bytes_ = total_bytes_ >= victim_bytes ? total_bytes_ - victim_bytes
                                                : 0U;
    entries_.erase(victim);
  }
  return qcore::result<void>::ok();
}

qcore::result<void> cache::put(const std::string& key,
                               std::span<const std::uint8_t> data) {
  if (key.empty() || key.size() > kMaxKeyBytes) {
    return qcore::result<void>::err(
        cache_error(qcore::errors::kInvalidArgument, "invalid cache key"));
  }
  const auto entry_bytes = accounted_entry_size(key, data.size());
  if (!entry_bytes.has_value()) {
    return qcore::result<void>::err(cache_error(
        qcore::errors::kInvalidArgument, "cache entry size overflow"));
  }
  const std::uint64_t accounted = entry_bytes.value();
  if (accounted > options_.quota_bytes) {
    return qcore::result<void>::err(cache_error(
        errors::kStorageDiskFull, "cache entry exceeds quota"));
  }
  if (data.size() > std::numeric_limits<std::size_t>::max() -
                        kEntryFixedHeader - key.size()) {
    return qcore::result<void>::err(cache_error(
        qcore::errors::kInvalidArgument, "cache entry size overflow"));
  }
  auto digest = qcore::security::sha256(data);
  if (!digest.has_value()) {
    return qcore::result<void>::err(digest.error());
  }
  std::vector<std::uint8_t> bytes;
  bytes.reserve(kEntryFixedHeader + key.size() + data.size());
  bytes.insert(bytes.end(), {'Q', 'C', 'A', 'C'});
  bytes.push_back(1);
  append_u16(bytes, static_cast<std::uint16_t>(key.size()));
  bytes.insert(bytes.end(), key.begin(), key.end());
  append_u64(bytes, data.size());
  bytes.insert(bytes.end(), digest.value().begin(), digest.value().end());
  bytes.insert(bytes.end(), data.begin(), data.end());

  auto target_path = entry_path(key);
  if (!target_path.has_value()) {
    return qcore::result<void>::err(target_path.error());
  }
  auto written = write_file_atomic(target_path.value(), bytes);
  if (!written.has_value()) {
    return written;
  }
  bool replaced = false;
  for (auto& entry : entries_) {
    if (entry.first == key) {
      const std::uint64_t old_bytes = entry.second.size;
      total_bytes_ =
          total_bytes_ >= old_bytes ? total_bytes_ - old_bytes : 0U;
      entry.second = entry_info{accounted, today()};
      replaced = true;
      break;
    }
  }
  if (!replaced) {
    entries_.emplace_back(key, entry_info{accounted, today()});
  }
  if (total_bytes_ > std::numeric_limits<std::uint64_t>::max() - accounted) {
    total_bytes_ = std::numeric_limits<std::uint64_t>::max();
  } else {
    total_bytes_ += accounted;
  }
  auto evicted = evict_to_quota(key);
  if (!evicted.has_value()) {
    return evicted;
  }
  return save_index();
}

qcore::result<std::vector<std::uint8_t>> cache::get(const std::string& key) {
  bool known = false;
  for (const auto& entry : entries_) {
    if (entry.first == key) {
      known = true;
      break;
    }
  }
  if (!known) {
    return qcore::result<std::vector<std::uint8_t>>::err(
        cache_error(errors::kStorageNotFound, "cache miss"));
  }
  auto target_path = entry_path(key);
  if (!target_path.has_value()) {
    return qcore::result<std::vector<std::uint8_t>>::err(target_path.error());
  }
  auto bytes = read_file_bytes(target_path.value());
  if (!bytes.has_value()) {
    return qcore::result<std::vector<std::uint8_t>>::err(bytes.error());
  }
  auto entry = parse_entry(bytes.value());
  if (!entry.has_value()) {
    if (entry.error().code == errors::kStorageCorrupt) {
      (void)erase(key);
    }
    return qcore::result<std::vector<std::uint8_t>>::err(entry.error());
  }
  if (entry.value().key != key) {
    (void)erase(key);
    return qcore::result<std::vector<std::uint8_t>>::err(
        cache_error(errors::kStorageCorrupt, "cache entry key mismatch"));
  }
  bool day_changed = false;
  for (auto& known_entry : entries_) {
    if (known_entry.first == key) {
      if (known_entry.second.last_day != today()) {
        known_entry.second.last_day = today();
        day_changed = true;
      }
      break;
    }
  }
  if (day_changed) {
    (void)save_index();
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(
      std::move(entry).take_value().payload);
}

qcore::result<void> cache::erase(const std::string& key) {
  for (auto it = entries_.begin(); it != entries_.end(); ++it) {
    if (it->first == key) {
      auto target_path = entry_path(key);
      if (!target_path.has_value()) {
        return qcore::result<void>::err(target_path.error());
      }
      std::error_code ec;
      if (!remove_entry_file(target_path.value(), ec)) {
        return qcore::result<void>::err(cache_error(
            errors::kStorageIoFailed,
            "failed to remove cache entry: " + ec.message()));
      }
      const std::uint64_t removed_bytes =
          static_cast<std::uint64_t>(it->second.size);
      total_bytes_ = total_bytes_ >= removed_bytes
                         ? total_bytes_ - removed_bytes
                         : 0U;
      entries_.erase(it);
      return save_index();
    }
  }
  return qcore::result<void>::ok();
}

qcore::result<void> cache::clear() {
  std::error_code first_ec;
  for (auto it = entries_.begin(); it != entries_.end();) {
    auto target_path = entry_path(it->first);
    if (!target_path.has_value()) {
      return qcore::result<void>::err(target_path.error());
    }
    std::error_code ec;
    if (remove_entry_file(target_path.value(), ec)) {
      const std::uint64_t removed_bytes =
          static_cast<std::uint64_t>(it->second.size);
      total_bytes_ = total_bytes_ >= removed_bytes
                         ? total_bytes_ - removed_bytes
                         : 0U;
      it = entries_.erase(it);
    } else {
      if (!first_ec) {
        first_ec = ec;
      }
      ++it;
    }
  }
  auto saved = save_index();
  if (first_ec) {
    return qcore::result<void>::err(cache_error(
        errors::kStorageIoFailed,
        "failed to remove one or more cache entries: " + first_ec.message()));
  }
  return saved;
}

}  // namespace qcore::storage
