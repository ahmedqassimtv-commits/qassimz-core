// qcore::storage::atomic_file — portable protocol over the I/O seam
// (Phase 05 PR 3). See atomic_file.hpp for the protocol contract.
#include "qcore/storage/atomic_file.hpp"

#include <atomic>
#include <string>
#include <system_error>

#include "io_backend.hpp"
#include "qcore/error.hpp"
#include "qcore/storage/errors.hpp"

namespace qcore::storage {
namespace {

qcore::error storage_error(int code, const std::string& message) {
  return qcore::error{code, message, "storage.atomic_file"};
}

bool is_temp_name(const std::filesystem::path& name) {
  const std::string text = name.filename().string();
  return text.find(".qtmp-") != std::string::npos;
}

std::filesystem::path temp_path_for(detail::io_backend& backend,
                                    const std::filesystem::path& target) {
  static std::atomic<std::uint64_t> counter{0};
  const std::uint64_t n = counter.fetch_add(1, std::memory_order_relaxed);
  std::filesystem::path temp = target;
  temp += ".qtmp-" + std::to_string(backend.process_id()) + "-" +
          std::to_string(n);
  return temp;
}

}  // namespace

namespace detail {

qcore::result<void> write_file_atomic_with_backend(
    io_backend& backend, const std::filesystem::path& path,
    std::span<const std::uint8_t> data,
    const atomic_write_options& options) {
  if (options.max_replace_attempts < 1 || options.first_backoff_ms < 0 ||
      options.max_backoff_ms < options.first_backoff_ms) {
    return qcore::result<void>::err(storage_error(
        qcore::errors::kInvalidArgument, "invalid atomic_write_options"));
  }
  const std::filesystem::path parent = path.parent_path();
  std::error_code ec;
  if (!parent.empty() && !std::filesystem::is_directory(parent, ec)) {
    return qcore::result<void>::err(storage_error(
        qcore::errors::kInvalidArgument,
        "atomic write parent directory does not exist: " + parent.string()));
  }

  const std::filesystem::path temp = temp_path_for(backend, path);
  auto cleanup_temp = [&backend, &temp]() { (void)backend.remove(temp); };

  auto created = backend.create_new(temp);
  if (!created.has_value()) {
    return qcore::result<void>::err(created.error());
  }
  qcore::security::unique_file_handle handle = std::move(created).take_value();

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

  // Retry policy lives here, with the budget: on replace, both
  // sharing violations (32/33) and ERROR_ACCESS_DENIED (5) are
  // retryable with the SAME full budget — Defender/AV holds surface
  // as 5 on MoveFileExW when the target is held without
  // FILE_SHARE_DELETE, and the two causes (AV hold vs genuine ACL
  // failure) cannot be discriminated by probing the target (replace
  // needs DELETE, not GENERIC_READ, so a read probe can succeed
  // while replace is still refused). A rare slow ACL failure
  // (10 attempts, 1375 ms of backoff) is far cheaper than failing
  // the normal Defender case. The backend only reports the raw
  // outcome; on exhaustion the original error (with its Win32 code)
  // is returned, so a genuine ACL failure stays visible.
  int backoff = options.first_backoff_ms;
  qcore::result<void> last = qcore::result<void>::err(storage_error(
      errors::kStorageIoFailed, "atomic replace not attempted"));
  for (int attempt = 1; attempt <= options.max_replace_attempts; ++attempt) {
    last = backend.replace(temp, path);
    if (last.has_value()) {
      return last;
    }
    const int code = last.error().code;
    const bool retryable = code == errors::kStorageSharingViolation ||
                           code == errors::kStorageAccessDenied;
    if (!retryable || attempt == options.max_replace_attempts) {
      break;
    }
    backend.sleep_ms(backoff);
    backoff = std::min(backoff * 2, options.max_backoff_ms);
  }
  cleanup_temp();
  return last;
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
