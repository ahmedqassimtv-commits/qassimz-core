// qcore::fonts::store — the local font store (ORDER 66 section 3.2).
//
// The bytes live in a qcore::storage::cache: SHA-256-keyed, quota-bounded
// (2 GB by default), integrity-checked on every read, evicted LRU. That
// cache is the only copy this module keeps of a font file, so the quota
// means what it says.
//
// Serving is a separate step on purpose. The UI needs a real file it can
// point @font-face at, and a cache entry carries a header, so it cannot be
// served as-is. `materialise` copies the verified payload to
// `<store>/served/files/<aa>/<sha256>.<ext>`, the same relative path the
// index uses, so the host can map `<store>/served` as a virtual host root
// and the UI asks for exactly the path the index named. `release` removes
// that copy again; the cached payload stays.
//
// Nothing here reads a file's mtime: verification is content hashes only,
// because the bytes may have been downloaded (ORDER 66 section 3.1).
#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string_view>
#include <vector>

#include "qcore/result.hpp"
#include "qcore/storage/cache.hpp"

namespace qcore::fonts {

// The two formats the index may name (ORDER 66 section 2.1). A real type
// rather than a bare string, so a call cannot pass the hash where the format
// belongs and the compiler says so instead of the reader.
enum class font_format : std::uint8_t { ttf, otf };

// "ttf" or "otf", the spelling the index uses and the served path carries.
[[nodiscard]] std::string_view to_string(font_format format) noexcept;

// The format an index entry names. Anything else is kFontsIndexInvalid.
[[nodiscard]] qcore::result<font_format> parse_format(std::string_view text);

// 2 GB, the quota ORDER 66 section 3.2 names for the font store.
inline constexpr std::uint64_t kDefaultStoreQuotaBytes = 2ULL * 1024ULL * 1024ULL * 1024ULL;

class font_store {
 public:
  // Opens (creating if absent) the store in `directory`. The caller secures
  // the directory first, exactly as it does for any other cache.
  static qcore::result<font_store> open(const std::filesystem::path& directory,
                                        std::uint64_t quota_bytes = kDefaultStoreQuotaBytes);

  font_store(font_store&&) noexcept = default;
  font_store& operator=(font_store&&) noexcept = default;
  font_store(const font_store&) = delete;
  font_store& operator=(const font_store&) = delete;
  ~font_store() = default;

  // Stores `bytes` under the content address `sha256`. No format is needed
  // here: the address is the whole identity of the bytes, and the extension
  // only names the served copy. The bytes are hashed first: a mismatch is
  // kFontsHashMismatch and nothing is written. A cache write that fails (including disk full) keeps
  // the storage module's own error, because that is what went wrong.
  qcore::result<void> put(std::string_view sha256, std::span<const std::uint8_t> bytes);

  // The verified payload, or kFontsFileMissing when the store does not hold
  // it (the caller fetches it), or kFontsCacheCorrupt when the stored bytes
  // failed integrity and were erased (the caller refetches once).
  qcore::result<std::vector<std::uint8_t>> read(std::string_view sha256);

  // Writes the verified payload to the served tree and returns its path.
  qcore::result<std::filesystem::path> materialise(std::string_view sha256, font_format format);

  // Removes the served copy; the cached payload stays. Absent is success.
  qcore::result<void> release(std::string_view sha256, font_format format);

  // Removes the cached payload and the served copy.
  qcore::result<void> erase(std::string_view sha256, font_format format);

  [[nodiscard]] std::uint64_t total_bytes() const noexcept { return cache_.total_bytes(); }
  [[nodiscard]] std::size_t entry_count() const noexcept { return cache_.entry_count(); }
  [[nodiscard]] const std::filesystem::path& directory() const noexcept { return directory_; }
  // The directory the host maps as a static virtual host root.
  [[nodiscard]] std::filesystem::path served_root() const;

 private:
  font_store(std::filesystem::path directory, qcore::storage::cache cache);

  [[nodiscard]] std::filesystem::path served_path(std::string_view sha256,
                                                  font_format format) const;
  // Reads and hash-checks one entry; the single place corruption becomes
  // kFontsCacheCorrupt.
  qcore::result<std::vector<std::uint8_t>> verified(std::string_view sha256);

  std::filesystem::path directory_;
  qcore::storage::cache cache_;
};

}  // namespace qcore::fonts
