// qcore::storage::cache implementation (Phase 05 PR 3).
#include "qcore/storage/cache.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <sstream>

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
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return qcore::result<std::vector<std::uint8_t>>::err(
        cache_error(errors::kStorageIoFailed, "cannot read cache entry"));
  }
  std::vector<std::uint8_t> data((std::istreambuf_iterator<char>(in)),
                                 std::istreambuf_iterator<char>());
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(data));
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
  const std::size_t header_size = 7 + key_len + 8 + 32;
  if (bytes.size() < header_size) {
    return corrupt("cache entry truncated");
  }
  const std::uint64_t payload_len = read_u64(bytes.data() + 7 + key_len);
  if (bytes.size() != header_size + payload_len) {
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

std::filesystem::path cache::entry_path(const std::string& key) const {
  auto digest = qcore::security::sha256(
      {reinterpret_cast<const std::uint8_t*>(key.data()), key.size()});
  // sha256 over a key cannot fail in practice; fall back to a fixed name
  // only if the crypto provider is unavailable (surfaces on put/get).
  const std::string name =
      digest.has_value() ? to_hex(digest.value()) : std::string("unavailable");
  return directory_ / (name + ".bin");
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
  if (std::filesystem::exists(index_file, ec)) {
    std::ifstream in(index_file, std::ios::binary);
    std::ostringstream buffer;
    buffer << in.rdbuf();
    auto parsed = qcore::json::parse(buffer.str());
    if (parsed.has_value() && parsed.value().is_object()) {
      const qcore::json::value* entries = parsed.value().find("entries");
      if (entries != nullptr && entries->is_object()) {
        for (const auto& member : entries->as_object()) {
          if (member.second.is_number()) {
            saved_days.emplace_back(
                member.first,
                static_cast<std::int64_t>(member.second.as_number()));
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
  for (const auto& file : it) {
    if (file.path().extension() != ".bin") {
      continue;
    }
    auto bytes = read_file_bytes(file.path());
    if (!bytes.has_value()) {
      continue;
    }
    auto entry = parse_entry(bytes.value());
    if (!entry.has_value()) {
      (void)std::filesystem::remove(file.path(), ec);
      continue;
    }
    std::int64_t day = opened.today();
    for (const auto& saved : saved_days) {
      if (saved.first == entry.value().key) {
        day = saved.second;
        break;
      }
    }
    opened.total_bytes_ += entry.value().payload.size();
    opened.entries_.emplace_back(
        entry.value().key,
        entry_info{entry.value().payload.size(), day});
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
    // Counted, not hidden: persistent index-write failure degrades
    // LRU recency across restarts (acceptable for a cache), and the
    // counter makes that degradation observable instead of silent.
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
    std::error_code ec;
    (void)std::filesystem::remove(entry_path(victim->first), ec);
    total_bytes_ -= victim->second.size;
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
  if (data.size() > options_.quota_bytes) {
    return qcore::result<void>::err(cache_error(
        errors::kStorageDiskFull, "cache entry exceeds quota"));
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

  auto written = write_file_atomic(entry_path(key), bytes);
  if (!written.has_value()) {
    return written;
  }
  bool replaced = false;
  for (auto& entry : entries_) {
    if (entry.first == key) {
      total_bytes_ -= entry.second.size;
      entry.second = entry_info{data.size(), today()};
      replaced = true;
      break;
    }
  }
  if (!replaced) {
    entries_.emplace_back(key, entry_info{data.size(), today()});
  }
  total_bytes_ += data.size();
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
  auto bytes = read_file_bytes(entry_path(key));
  if (!bytes.has_value()) {
    return qcore::result<std::vector<std::uint8_t>>::err(bytes.error());
  }
  auto entry = parse_entry(bytes.value());
  if (!entry.has_value()) {
    (void)erase(key);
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
    // Persist recency so eviction survives restarts. Best effort: the
    // payload was already read successfully, so a failed index write
    // must not turn a hit into an error.
    (void)save_index();
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(
      std::move(entry).take_value().payload);
}

qcore::result<void> cache::erase(const std::string& key) {
  for (auto it = entries_.begin(); it != entries_.end(); ++it) {
    if (it->first == key) {
      std::error_code ec;
      (void)std::filesystem::remove(entry_path(key), ec);
      total_bytes_ -= it->second.size;
      entries_.erase(it);
      return save_index();
    }
  }
  return qcore::result<void>::ok();
}

qcore::result<void> cache::clear() {
  std::error_code ec;
  for (const auto& entry : entries_) {
    (void)std::filesystem::remove(entry_path(entry.first), ec);
  }
  entries_.clear();
  total_bytes_ = 0;
  return save_index();
}

}  // namespace qcore::storage
