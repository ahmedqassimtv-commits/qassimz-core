// qcore::storage internal I/O seam (Phase 05 PR 3).
//
// atomic_file's portable protocol (temp naming, retry loop, cleanup) runs
// over this backend interface. Production backends: io_backend_win32.cpp /
// io_backend_posix.cpp. Tests inject faults through a fake implementation
// in tests/io_backend_fake.hpp (QASSIMZ_TESTING test target only — this
// header is internal to src/ and never installed).
#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

#include "qcore/result.hpp"
#include "qcore/security/process_hardening.hpp"
#include "qcore/storage/atomic_file.hpp"

namespace qcore::storage::detail {

class io_backend {
 public:
  io_backend() = default;
  virtual ~io_backend() = default;

  io_backend(const io_backend&) = delete;
  io_backend& operator=(const io_backend&) = delete;
  io_backend(io_backend&&) = delete;
  io_backend& operator=(io_backend&&) = delete;

  // Creates a new empty file at `path` (must not exist).
  virtual qcore::result<qcore::security::unique_file_handle> create_new(
      const std::filesystem::path& path) = 0;
  // Opens `path` for appending, creating it if absent (journal files).
  virtual qcore::result<qcore::security::unique_file_handle> open_append(
      const std::filesystem::path& path) = 0;
  // Opens/creates `path` with read+write access. Required by LockFileEx
  // and SetEndOfFile: FILE_APPEND_DATA alone is rejected by both with
  // ERROR_ACCESS_DENIED (runs #85 and #88). This is the single
  // definition of read/write rights; call sites name their intent
  // through the alias below or this name directly.
  virtual qcore::result<qcore::security::unique_file_handle> open_read_write(
      const std::filesystem::path& path) = 0;
  // Lock-file opener: read/write today, but kept as its own name so the
  // lock and truncate paths can diverge in share mode later without one
  // silently changing the other.
  qcore::result<qcore::security::unique_file_handle> open_lock_file(
      const std::filesystem::path& path) {
    return open_read_write(path);
  }
  // Takes an exclusive advisory lock on the open file without blocking.
  // Contention reports kStorageAlreadyRunning.
  virtual qcore::result<void> try_lock(
      const qcore::security::unique_file_handle& handle) = 0;
  // Releases a lock taken with try_lock (closing also releases).
  virtual qcore::result<void> unlock(
      const qcore::security::unique_file_handle& handle) = 0;
  // Truncates the open file to `size` bytes (lock-file holder record).
  virtual qcore::result<void> truncate(
      const qcore::security::unique_file_handle& handle,
      std::uint64_t size) = 0;
  // Writes all bytes; partial writes loop internally.
  virtual qcore::result<void> write_all(
      const qcore::security::unique_file_handle& handle,
      std::span<const std::uint8_t> data) = 0;
  // Flushes file data to durable storage (FlushFileBuffers / fsync).
  virtual qcore::result<void> flush(
      const qcore::security::unique_file_handle& handle) = 0;
  // Closes the handle (idempotent; empty handle is a no-op success).
  virtual qcore::result<void> close(
      qcore::security::unique_file_handle& handle) = 0;
  // Atomically replaces `target` with `temp` (same directory). Reports
  // the raw outcome (sharing violation / access denied / other); the
  // caller (atomic_file) owns the retry policy and budget.
  virtual qcore::result<void> replace(const std::filesystem::path& temp,
                                      const std::filesystem::path& target) = 0;
  // Removes a file; missing file is success.
  virtual qcore::result<void> remove(const std::filesystem::path& path) = 0;
  // Lists regular-file names directly inside `directory` (empty when the
  // directory does not exist).
  virtual qcore::result<std::vector<std::filesystem::path>> list_files(
      const std::filesystem::path& directory) = 0;
  // Current process id, for temp-file naming.
  virtual std::uint32_t process_id() = 0;
  // Sleeps `ms` milliseconds (retry backoff; faked in tests).
  virtual void sleep_ms(int ms) = 0;
};

// The production backend for this platform (function-local static).
io_backend& default_io_backend();

// Atomic write over an explicit backend (the test seam entry point).
qcore::result<void> write_file_atomic_with_backend(
    io_backend& backend, const std::filesystem::path& path,
    std::span<const std::uint8_t> data,
    const atomic_write_options& options);

qcore::result<void> cleanup_orphan_temps_with_backend(
    io_backend& backend, const std::filesystem::path& directory);

}  // namespace qcore::storage::detail
