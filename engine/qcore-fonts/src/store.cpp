// qcore::fonts::store — implementation (ORDER 66 section 3.2).
#include "qcore/fonts/store.hpp"

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <string>
#include <system_error>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/fonts/errors.hpp"
#include "qcore/security/crypto.hpp"
#include "qcore/storage/errors.hpp"

namespace qcore::fonts {
namespace {

qcore::error store_error(int code, std::string message) {
  return make_error(code, std::move(message), errors::kCategory);
}

bool known_format(std::string_view format) noexcept { return format == "ttf" || format == "otf"; }

bool is_sha256_text(std::string_view text) noexcept {
  if (text.size() != 64) return false;
  for (const char ch : text) {
    const bool digit = ch >= '0' && ch <= '9';
    const bool lower = ch >= 'a' && ch <= 'f';
    if (!digit && !lower) return false;
  }
  return true;
}

std::string hex_of(const qcore::security::sha256_digest& digest) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string out;
  out.reserve(digest.size() * 2);
  for (const std::uint8_t byte : digest) {
    out.push_back(kDigits[byte >> 4]);
    out.push_back(kDigits[static_cast<std::size_t>(byte & 0x0FU)]);
  }
  return out;
}

qcore::result<std::string> hash_hex(std::span<const std::uint8_t> bytes) {
  auto digest = qcore::security::sha256(bytes);
  if (!digest.has_value()) return qcore::result<std::string>::err(digest.error());
  return qcore::result<std::string>::ok(hex_of(digest.value()));
}

qcore::result<void> write_file(const std::filesystem::path& path,
                               std::span<const std::uint8_t> bytes) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  if (ec) {
    return qcore::result<void>::err(
        store_error(errors::kFontsSourceFailed, "cannot create " + path.parent_path().string()));
  }
  const std::filesystem::path temporary = std::filesystem::path(path.string() + ".part");
  {
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    if (!out) {
      return qcore::result<void>::err(
          store_error(errors::kFontsSourceFailed, "cannot open " + temporary.string()));
    }
    out.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    if (!out) {
      return qcore::result<void>::err(
          store_error(errors::kFontsSourceFailed, "cannot write " + temporary.string()));
    }
  }
  std::filesystem::rename(temporary, path, ec);
  if (ec) {
    std::filesystem::remove(temporary, ec);
    return qcore::result<void>::err(
        store_error(errors::kFontsSourceFailed, "cannot place " + path.string()));
  }
  return qcore::result<void>::ok();
}

}  // namespace

font_store::font_store(std::filesystem::path directory, qcore::storage::cache cache)
    : directory_(std::move(directory)), cache_(std::move(cache)) {}

qcore::result<font_store> font_store::open(const std::filesystem::path& directory,
                                          std::uint64_t quota_bytes) {
  qcore::storage::cache_options options;
  options.quota_bytes = quota_bytes;
  auto cache = qcore::storage::cache::open(directory, options);
  if (!cache.has_value()) return qcore::result<font_store>::err(cache.error());
  return qcore::result<font_store>::ok(font_store(directory, std::move(cache).take_value()));
}

std::filesystem::path font_store::served_root() const { return directory_ / "served"; }

std::filesystem::path font_store::served_path(std::string_view sha256,
                                             std::string_view format) const {
  return served_root() / "files" / std::string(sha256.substr(0, 2)) /
         (std::string(sha256) + "." + std::string(format));
}

qcore::result<void> font_store::put(std::string_view sha256, std::string_view format,
                                    std::span<const std::uint8_t> bytes) {
  if (!is_sha256_text(sha256)) {
    return qcore::result<void>::err(store_error(
        errors::kFontsIndexInvalid, "content address is not 64 lowercase hex characters"));
  }
  if (!known_format(format)) {
    return qcore::result<void>::err(
        store_error(errors::kFontsIndexInvalid, "format is neither ttf nor otf"));
  }
  auto actual = hash_hex(bytes);
  if (!actual.has_value()) return qcore::result<void>::err(actual.error());
  if (actual.value() != sha256) {
    return qcore::result<void>::err(
        store_error(errors::kFontsHashMismatch,
                    "bytes hash to " + actual.value() + ", not " + std::string(sha256)));
  }
  auto stored = cache_.put(std::string(sha256), bytes);
  if (!stored.has_value()) return qcore::result<void>::err(stored.error());
  return qcore::result<void>::ok();
}

qcore::result<std::vector<std::uint8_t>> font_store::verified(std::string_view sha256,
                                                             std::string_view format) {
  if (!is_sha256_text(sha256)) {
    return qcore::result<std::vector<std::uint8_t>>::err(store_error(
        errors::kFontsIndexInvalid, "content address is not 64 lowercase hex characters"));
  }
  if (!known_format(format)) {
    return qcore::result<std::vector<std::uint8_t>>::err(
        store_error(errors::kFontsIndexInvalid, "format is neither ttf nor otf"));
  }
  auto payload = cache_.get(std::string(sha256));
  if (!payload.has_value()) {
    if (payload.error().code == qcore::storage::errors::kStorageCorrupt) {
      // The cache erased the entry already; the caller refetches once.
      return qcore::result<std::vector<std::uint8_t>>::err(
          store_error(errors::kFontsCacheCorrupt,
                      "cached font " + std::string(sha256) + " was corrupt and has been erased"));
    }
    if (payload.error().code == qcore::storage::errors::kStorageNotFound) {
      return qcore::result<std::vector<std::uint8_t>>::err(store_error(
          errors::kFontsFileMissing, "font " + std::string(sha256) + " is not in the store"));
    }
    return qcore::result<std::vector<std::uint8_t>>::err(payload.error());
  }
  auto actual = hash_hex(payload.value());
  if (!actual.has_value()) return qcore::result<std::vector<std::uint8_t>>::err(actual.error());
  if (actual.value() != sha256) {
    auto erased = cache_.erase(std::string(sha256));
    (void)erased;
    return qcore::result<std::vector<std::uint8_t>>::err(
        store_error(errors::kFontsCacheCorrupt,
                    "cached font " + std::string(sha256) + " hashes to " + actual.value()));
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(payload).take_value());
}

qcore::result<std::vector<std::uint8_t>> font_store::read(std::string_view sha256,
                                                          std::string_view format) {
  return verified(sha256, format);
}

qcore::result<std::filesystem::path> font_store::materialise(std::string_view sha256,
                                                            std::string_view format) {
  auto payload = verified(sha256, format);
  if (!payload.has_value()) return qcore::result<std::filesystem::path>::err(payload.error());
  const std::filesystem::path path = served_path(sha256, format);
  auto written = write_file(path, payload.value());
  if (!written.has_value()) return qcore::result<std::filesystem::path>::err(written.error());
  return qcore::result<std::filesystem::path>::ok(path);
}

qcore::result<void> font_store::release(std::string_view sha256, std::string_view format) {
  if (!is_sha256_text(sha256) || !known_format(format)) {
    return qcore::result<void>::err(
        store_error(errors::kFontsIndexInvalid, "content address or format is not valid"));
  }
  std::error_code ec;
  std::filesystem::remove(served_path(sha256, format), ec);
  return qcore::result<void>::ok();
}

qcore::result<void> font_store::erase(std::string_view sha256, std::string_view format) {
  auto released = release(sha256, format);
  if (!released.has_value()) return released;
  auto erased = cache_.erase(std::string(sha256));
  if (!erased.has_value() && erased.error().code != qcore::storage::errors::kStorageNotFound) {
    return qcore::result<void>::err(erased.error());
  }
  return qcore::result<void>::ok();
}

}  // namespace qcore::fonts
