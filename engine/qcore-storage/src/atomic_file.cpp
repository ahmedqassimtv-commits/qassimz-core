// qcore::storage::atomic_file — portable protocol over the I/O seam
// (Phase 05 PR 3). See atomic_file.hpp for the protocol contract.
#include "qcore/storage/atomic_file.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <system_error>

#include "io_backend.hpp"
#include "qcore/error.hpp"
#include "qcore/storage/errors.hpp"

namespace qcore::storage {
namespace {

qcore::error storage_error(int code, const std::string& message) {
  return qcore::error{code, message, "storage.atomic_file"};
}

std::string path_to_utf8(const std::filesystem::path& path) {
  const std::u8string utf8 = path.u8string();
  return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
}

bool is_temp_name(const std::filesystem::path& name) {
  // D-36: match only the exact temp shapes this module creates,
  // anchored at the end of the filename: the current
  // <target>.qtmp-<pid>-<counter>-<hex> (D-37) and the legacy
  // two-segment <target>.qtmp-<pid>-<counter> from before D-37,
  // accepted deliberately so the startup sweep still collects
  // temps orphaned by older builds. A substring match deleted
  // lookalike user files such as notes.qtmp-final.txt during the
  // startup sweep.
  const std::u8string text = name.filename().u8string();
  const std::size_t marker = text.rfind(u8".qtmp-");
  if (marker == std::u8string::npos || marker == 0) {
    return false;
  }
  const std::u8string_view tail(text.data() + marker + 6,
                                text.size() - marker - 6);
  const std::size_t dash = tail.find(u8'-');
  if (dash == std::u8string_view::npos || dash == 0 ||
      dash + 1 >= tail.size()) {
    return false;
  }
  const auto all_digits = [](std::u8string_view part) {
    return std::all_of(part.begin(), part.end(), [](char8_t c) {
      return c >= u8'0' && c <= u8'9';
    });
  };
  return all_digits(tail.substr(0, dash)) &&
         [&] {
           const std::u8string_view rest = tail.substr(dash + 1);
           const std::size_t second = rest.find(u8'-');
           if (second == std::u8string_view::npos) {
             return all_digits(rest);
           }
           // D-37 shape: <pid>-<counter>-<hex random>.
           if (second == 0 || second + 1 >= rest.size() ||
               !all_digits(rest.substr(0, second))) {
             return false;
           }
           return std::all_of(rest.begin() + static_cast<std::ptrdiff_t>(second) + 1,
                              rest.end(), [](char8_t c) {
                                return (c >= u8'0' && c <= u8'9') ||
                                       (c >= u8'a' && c <= u8'f');
                              });
         }();
}

bool valid_options(const atomic_write_options& options) {
  return options.max_replace_attempts >= 1 &&
         options.max_access_denied_attempts >= 1 &&
         options.first_backoff_ms >= 0 &&
         options.max_backoff_ms >= options.first_backoff_ms;
}

std::uint64_t random_temp_component() {
  // D-37: a boot/process-unique random part so a stale temp left by
  // a crashed process with a reused PID cannot collide with this
  // process's first temp name. Seeded once per process.
  static std::atomic<std::uint64_t> state = [] {
    std::random_device device;
    const std::uint64_t seed =
        (static_cast<std::uint64_t>(device()) << 32U) |
        static_cast<std::uint64_t>(device());
    return seed == 0 ? std::uint64_t{0x9e3779b97f4a7c15ULL} : seed;
  }();
  // SplitMix64 step: cheap, thread-safe, no shared engine state.
  std::uint64_t z = state.fetch_add(0x9e3779b97f4a7c15ULL,
                                    std::memory_order_relaxed) +
                    0x9e3779b97f4a7c15ULL;
  z = (z ^ (z >> 30U)) * 0xbf58476d1ce4e5b9ULL;
  z = (z ^ (z >> 27U)) * 0x94d049bb133111ebULL;
  return z ^ (z >> 31U);
}

std::string hex_component(std::uint64_t value) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out(16, '0');
  for (int i = 15; i >= 0; --i) {
    out[static_cast<std::size_t>(i)] = kHex[value & 0xfU];
    value >>= 4U;
  }
  return out;
}

std::filesystem::path temp_path_for(detail::io_backend& backend,
                                    const std::filesystem::path& target) {
  static std::atomic<std::uint64_t> counter{0};
  const std::uint64_t n = counter.fetch_add(1, std::memory_order_relaxed);
  std::filesystem::path temp = target;
  temp += ".qtmp-" + std::to_string(backend.process_id()) + "-" +
          std::to_string(n) + "-" + hex_component(random_temp_component());
  return temp;
}

}  // namespace

namespace detail {

qcore::result<void> replace_with_retry(
    io_backend& backend, const std::filesystem::path& temp,
    const std::filesystem::path& target,
    const atomic_write_options& options) {
  if (!valid_options(options)) {
    return qcore::result<void>::err(storage_error(
        qcore::errors::kInvalidArgument, "invalid atomic_write_options"));
  }
  // Sharing violations (32/33) get the full max_replace_attempts budget.
  // ERROR_ACCESS_DENIED (5) gets a tighter max_access_denied_attempts cap
  // (STO-06) so brief AV locks can still recover without stalling genuine
  // ACL failures for the full sharing-violation budget.
  // GAP-02: the real Defender lock is not reproducible on hosted
  // CI; the manual smoke + self-hosted nightly plan is
  // docs/DEFENDER_SMOKE_PLAN.md (Issue #26).
  int backoff = options.first_backoff_ms;
  int access_denied_attempts = 0;
  qcore::result<void> last = qcore::result<void>::err(storage_error(
      errors::kStorageIoFailed, "atomic replace not attempted"));
  for (int attempt = 1; attempt <= options.max_replace_attempts; ++attempt) {
    last = backend.replace(temp, target);
    if (last.has_value()) {
      return last;
    }
    const int code = last.error().code;
    bool retryable = false;
    if (code == errors::kStorageSharingViolation) {
      retryable = attempt < options.max_replace_attempts;
    } else if (code == errors::kStorageAccessDenied) {
      ++access_denied_attempts;
      retryable = access_denied_attempts < options.max_access_denied_attempts &&
                  attempt < options.max_replace_attempts;
    }
    if (!retryable) {
      break;
    }
    backend.sleep_ms(backoff);
    backoff = std::min(backoff * 2, options.max_backoff_ms);
  }
  return last;
}

int classify_parent_stat_error(const std::error_code& ec,
                               bool parent_is_directory,
                               bool blocking_ancestor_is_file) {
  if (!ec) {
    return parent_is_directory ? qcore::errors::kOk
                               : errors::kStorageIoFailed;
  }
  if (ec == std::errc::no_such_file_or_directory) {
    return blocking_ancestor_is_file ? errors::kStorageIoFailed
                                     : qcore::errors::kInvalidArgument;
  }
  if (ec == std::errc::permission_denied) {
    return errors::kStorageAccessDenied;
  }
  return errors::kStorageIoFailed;
}

qcore::result<void> write_file_atomic_with_backend(
    io_backend& backend, const std::filesystem::path& path,
    std::span<const std::uint8_t> data,
    const atomic_write_options& options) {
  if (!valid_options(options)) {
    return qcore::result<void>::err(storage_error(
        qcore::errors::kInvalidArgument, "invalid atomic_write_options"));
  }
  const std::filesystem::path parent = path.parent_path();
  if (!parent.empty()) {
    std::error_code ec;
    const bool parent_is_directory = std::filesystem::is_directory(parent, ec);
    bool blocking_ancestor_is_file = false;
    if (ec == std::errc::no_such_file_or_directory) {
      // D-38: Windows reports ERROR_PATH_NOT_FOUND both for a
      // missing parent and for a parent under a regular file
      // (Linux: ENOTDIR). Walk up to the nearest existing ancestor:
      // if it is not a directory, this is a file-blocked parent
      // (kStorageIoFailed), not a missing directory. Bound both by
      // root stability (parent_path() == self at "/", "C:\", or
      // UNC roots) and a 64-step cap so an erroring root can never
      // loop indefinitely.
      constexpr int kMaxAncestorWalkDepth = 64;
      std::filesystem::path ancestor = parent.parent_path();
      for (int depth = 0; depth < kMaxAncestorWalkDepth && !ancestor.empty();
           ++depth) {
        std::error_code ancestor_ec;
        const bool ancestor_is_directory =
            std::filesystem::is_directory(ancestor, ancestor_ec);
        if (!ancestor_ec) {
          if (!ancestor_is_directory) {
            blocking_ancestor_is_file = true;
          }
          break;
        }
        const std::filesystem::path next = ancestor.parent_path();
        if (next == ancestor) {
          break;
        }
        ancestor = next;
      }
    }
    const int code = classify_parent_stat_error(ec, parent_is_directory,
                                                blocking_ancestor_is_file);
    if (code != qcore::errors::kOk) {
      std::string message;
      if (!ec) {
        message = "atomic write parent exists but is not a directory: " +
                  path_to_utf8(parent);
      } else if (code == qcore::errors::kInvalidArgument) {
        message = "atomic write parent directory does not exist: " +
                  path_to_utf8(parent);
      } else {
        message = "atomic write parent directory check failed: " +
                  path_to_utf8(parent) + ": " + ec.message();
      }
      return qcore::result<void>::err(storage_error(code, message));
    }
  }

  // D-37: bounded retry on a temp-name collision. A stale temp
  // from a crashed process can occupy the first generated name;
  // regenerate and retry instead of failing the write. Only a
  // collision (the temp path exists after the failed create) is
  // retried — any other create failure returns immediately.
  constexpr int kMaxTempCreateAttempts = 8;
  std::filesystem::path temp;
  // F-06: no synthetic pre-loop error — the loop always assigns
  // `created` before any read (attempt 0 runs unconditionally), so
  // an optional states the real invariant.
  std::optional<qcore::result<qcore::security::unique_file_handle>> created;
  for (int attempt = 0; attempt < kMaxTempCreateAttempts; ++attempt) {
    temp = temp_path_for(backend, path);
    created = backend.create_new(temp);
    if (created->has_value()) {
      break;
    }
    // F-04: collision detection goes through the backend — a
    // backend that does not touch the real filesystem would
    // otherwise always report non-collision here.
    auto temp_exists = backend.exists(temp);
    if (!temp_exists.has_value() || !temp_exists.value()) {
      return qcore::result<void>::err(created->error());
    }
  }
  if (!created->has_value()) {
    return qcore::result<void>::err(created->error());
  }
  auto cleanup_temp = [&backend, &temp]() { (void)backend.remove(temp); };
  qcore::security::unique_file_handle handle =
      std::move(created).value().take_value();

  auto written = backend.write_all(handle, data);
  if (!written.has_value()) {
    (void)backend.close(handle);
    cleanup_temp();
    return written;
  }
  auto flushed = backend.flush(handle);
  if (!flushed.has_value()) {
    (void)backend.close(handle);
    cleanup_temp();
    return flushed;
  }
  auto closed = backend.close(handle);
  if (!closed.has_value()) {
    cleanup_temp();
    return closed;
  }

  auto replaced = replace_with_retry(backend, temp, path, options);
  if (!replaced.has_value()) {
    cleanup_temp();
  }
  return replaced;
}

qcore::result<void> cleanup_orphan_temps_with_backend(
    io_backend& backend, const std::filesystem::path& directory) {
  auto listed = backend.list_files(directory);
  if (!listed.has_value()) {
    return qcore::result<void>::err(listed.error());
  }
  // Best-effort sweep: one temp held by an AV scan must not stop the
  // rest from being removed. Attempt every temp, then report the first
  // failure (the caller logs it; startup is never blocked on cleanup).
  qcore::result<void> first_failure = qcore::result<void>::ok();
  for (const auto& file : listed.value()) {
    if (is_temp_name(file)) {
      auto removed = backend.remove(file);
      if (!removed.has_value() && first_failure.has_value()) {
        first_failure = removed;
      }
    }
  }
  return first_failure;
}

}  // namespace detail

qcore::result<void> write_file_atomic(const std::filesystem::path& path,
                                      std::span<const std::uint8_t> data,
                                      const atomic_write_options& options) {
  return detail::write_file_atomic_with_backend(detail::default_io_backend(),
                                                path, data, options);
}

qcore::result<void> cleanup_orphan_temps(
    const std::filesystem::path& directory) {
  return detail::cleanup_orphan_temps_with_backend(
      detail::default_io_backend(), directory);
}

}  // namespace qcore::storage
