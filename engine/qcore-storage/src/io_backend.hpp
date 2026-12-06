// qcore::storage internal I/O seam (Phase 05 PR 3).
//
// atomic_file's portable protocol (temp naming, retry loop, cleanup) runs
// over this backend interface. Production backends: io_backend_win32.cpp /
// io_backend_posix.cpp. Tests inject faults through a fake implementation
// in tests/io_backend_fake.hpp (QASSIMZ_TESTING test target only — this
// header is internal to src/ and never installed).
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <system_error>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/result.hpp"
#include "qcore/security/process_hardening.hpp"
#include "qcore/storage/atomic_file.hpp"
#include "qcore/storage/errors.hpp"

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
  // ERROR_ACCESS_DENIED (runs #85 and #88).
  virtual qcore::result<qcore::security::unique_file_handle> open_read_write(
      const std::filesystem::path& path) = 0;
  // Opens/creates a lock file without following symlinks or NTFS reparse
  // points (STO-08). Rejects reparse points with kSecurityReparsePointRejected.
  virtual qcore::result<qcore::security::unique_file_handle> open_lock_file(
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
  // Writes all bytes; partial writes loop internally and 0-byte progress
  // returns kStorageIoFailed (STO-05).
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
  // F-04: whether `path` exists in THIS backend's storage. The
  // D-37 temp-collision check goes through the backend, never
  // std::filesystem directly, so a backend that does not touch the
  // real filesystem still reports its own collisions.
  virtual qcore::result<bool> exists(
      const std::filesystem::path& path) = 0;
  // F-11: reads the whole file at `path` through THIS backend.
  // The journal open path goes through here, never std::ifstream,
  // so a backend that does not touch the real filesystem (or a
  // test fake injecting a read fault) is honoured on the read
  // side exactly like the write side. Missing file is an error
  // (kStorageIoFailed); callers that treat absence specially ask
  // exists() first.
  virtual qcore::result<std::vector<std::uint8_t>> read_all(
      const std::filesystem::path& path) = 0;
  // Lists regular-file names directly inside `directory` (empty when the
  // directory does not exist; propagates I/O and non-directory errors).
  virtual qcore::result<std::vector<std::filesystem::path>> list_files(
      const std::filesystem::path& directory) = 0;
  // Current process id, for temp-file naming.
  virtual std::uint32_t process_id() = 0;
  // Sleeps `ms` milliseconds (retry backoff; faked in tests).
  virtual void sleep_ms(int ms) = 0;
};

// Shared write-all loop used by both Win32 and POSIX backends (STO-05).
// Treats a 0-byte write return while bytes remain as kStorageIoFailed so
// a stalled handle can never spin forever.
template <typename WriteChunkFn>
qcore::result<void> write_all_loop(std::span<const std::uint8_t> data,
                                   const char* category,
                                   WriteChunkFn&& write_chunk) {
  std::size_t done = 0;
  while (done < data.size()) {
    auto chunk_result = write_chunk(data.subspan(done));
    if (!chunk_result.has_value()) {
      return qcore::result<void>::err(chunk_result.error());
    }
    const std::size_t written = chunk_result.value();
    if (written == 0U) {
      return qcore::result<void>::err(qcore::error{
          errors::kStorageIoFailed, "write made zero progress", category});
    }
    if (written > data.size() - done) {
      return qcore::result<void>::err(qcore::error{
          errors::kStorageIoFailed, "write reported more bytes than requested",
          category});
    }
    done += written;
  }
  return qcore::result<void>::ok();
}

// The production backend for this platform (function-local static).
io_backend& default_io_backend();

// Shared bounded replace-retry helper used by both atomic_file and database
// backup commits (STO-06, STO-15).
qcore::result<void> replace_with_retry(
    io_backend& backend, const std::filesystem::path& temp,
    const std::filesystem::path& target,
    const atomic_write_options& options);

// D-38: classifies the parent-directory stat outcome into a qcore
// error code (kOk when parent is a directory, kInvalidArgument when
// genuinely absent, kStorageAccessDenied on permission_denied,
// kStorageIoFailed when blocked by a regular file or other stat error).
int classify_parent_stat_error(const std::error_code& ec,
                               bool parent_is_directory,
                               bool blocking_ancestor_is_file);

// Atomic write over an explicit backend (the test seam entry point).
qcore::result<void> write_file_atomic_with_backend(
    io_backend& backend, const std::filesystem::path& path,
    std::span<const std::uint8_t> data,
    const atomic_write_options& options);

qcore::result<void> cleanup_orphan_temps_with_backend(
    io_backend& backend, const std::filesystem::path& directory);

}  // namespace qcore::storage::detail
