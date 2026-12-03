// qcore::storage::atomic_file — crash-safe whole-file replacement
// (Phase 05 PR 3).
//
// Protocol: write to a uniquely named temp file in the SAME directory as
// the target (same volume), FlushFileBuffers/fsync, close, then atomically
// replace the target (MoveFileExW MOVEFILE_WRITE_THROUGH on Windows,
// rename + directory fsync on POSIX). Replace is retried a bounded number
// of times on sharing violations (Windows Defender routinely holds files
// open briefly during scans) and a smaller bounded number of times on
// ERROR_ACCESS_DENIED. A crash at any point leaves either the old file
// fully intact or the new file fully in place; orphaned temp files are
// removed by cleanup_orphan_temps() at startup.
//
// Pure C++20 public header: no <windows.h>. The I/O seam used for fault
// injection lives in src/io_backend.hpp (internal); the test fake is a
// separate test header under QASSIMZ_TESTING.
#pragma once

#include <cstdint>
#include <filesystem>
#include <span>

#include "qcore/result.hpp"

namespace qcore::storage {

struct atomic_write_options {
  // Bounded replace retries on sharing violations (Defender locks).
  int max_replace_attempts = 10;
  // Tighter retry cap for ERROR_ACCESS_DENIED so genuine ACL failures
  // surface quickly while brief AV holds still get a short retry window.
  int max_access_denied_attempts = 3;
  // Backoff between attempts: starts at first_backoff_ms, doubles each
  // retry, capped at max_backoff_ms.
  int first_backoff_ms = 25;
  int max_backoff_ms = 200;
};

// Atomically replaces `path` with `data`. The parent directory must exist
// (callers secure it via qcore::security::secure_data_directory first).
// Errors: kStorageDiskFull, kStorageSharingViolation (retries exhausted),
// kStorageAccessDenied, kStorageIoFailed, kInvalidArgument (bad options /
// missing parent).
qcore::result<void> write_file_atomic(
    const std::filesystem::path& path, std::span<const std::uint8_t> data,
    const atomic_write_options& options = {});

// Removes orphaned atomic-write temp files (`*.qtmp-*`) directly inside
// `directory`. Only files matching the temp pattern are touched; a
// missing directory is not an error.
qcore::result<void> cleanup_orphan_temps(
    const std::filesystem::path& directory);

}  // namespace qcore::storage
