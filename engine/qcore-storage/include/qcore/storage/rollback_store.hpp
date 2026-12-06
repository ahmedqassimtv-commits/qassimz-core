// qcore::storage::persistent_rollback_guard — DPAPI-protected persistent
// rollback/revocation store (Phase 05 PR 4, decision D7).
//
// Implements qcore::security::rollback_guard (PR 2) over an independent
// file in the data directory, deliberately decoupled from the SQLite
// database so signature verification never depends on database
// availability. The same store carries the last successful revocation
// check timestamp (the D2 30-day offline cap reads it).
//
// On-disk format: a QSEC DPAPI envelope (dpapi.hpp) wrapping strict JSON:
//   {"versions":{"<payload-type-id>":<n>,...},"last_revocation_check":<unix>}
// Unknown keys are rejected; payload type ids are fixed code constants
// (validated identifier shape), never free text.
//
// Failure & bounds contract (SEC-12, SEC-13, SEC-14, SEC-15):
//   * Truly absent file (!ec && !exists) means first run (empty state).
//   * Any OS error probing the path or parent directory (e.g. ENOTDIR,
//     EACCES / ERROR_ACCESS_DENIED) fails closed with kStorageIoFailed.
//   * Reparse points / symlinks are rejected before reading with
//     kSecurityReparsePointRejected.
//   * Store files larger than kMaxRollbackStoreBytes (1 MiB) are rejected
//     before reading into memory.
//   * Decrypted plaintext and serialized JSON buffers are wiped with
//     secure_zero() on both success and failure paths.
//   * Both version counters and revocation timestamps must stay within
//     [0, 2^53 - 1] so double-backed JSON round-trips without precision loss.
//
// Concurrency contract (SEC-05, SEC-06):
//   * Thread-safe within a process via an internal std::mutex.
//   * Safe across multiple instances and processes sharing the same store
//     path via an advisory OS lock file (<path>.lock): mutating operations
//     acquire the lock, reload and merge the latest on-disk state, verify
//     monotonicity, and persist atomically via write_file_atomic() BEFORE
//     returning success (amendment 5).
//
// Pure C++20 public header: no <windows.h>, no vendor types.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>

#include "qcore/result.hpp"
#include "qcore/security/signature.hpp"

namespace qcore::storage {

inline constexpr std::size_t kMaxRollbackStoreBytes =
    std::size_t{1024} * 1024U;

class persistent_rollback_guard final : public qcore::security::rollback_guard {
 public:
  persistent_rollback_guard() = default;
  persistent_rollback_guard(const persistent_rollback_guard&) = delete;
  persistent_rollback_guard& operator=(const persistent_rollback_guard&) =
      delete;
  // The rollback_guard base is non-movable, so open() returns a
  // unique_ptr rather than a value.
  persistent_rollback_guard(persistent_rollback_guard&&) = delete;
  persistent_rollback_guard& operator=(persistent_rollback_guard&&) = delete;
  ~persistent_rollback_guard() override = default;

  // Opens the store at `path` (conventionally
  // <data-dir>/rollback-state.qsec). Truly missing file = first run.
  static qcore::result<std::unique_ptr<persistent_rollback_guard>> open(
      const std::filesystem::path& path);

  qcore::result<std::uint64_t> highest_seen(
      std::string_view payload_type) const override;
  // Atomically reloads, verifies `version > highest_seen`, and persists.
  // Version 0 is malformed and rejected with kInvalidArgument (F-01);
  // a genuine non-increasing version above 0 is rejected with
  // kSecurityRollbackRejected.
  qcore::result<void> record_seen(std::string_view payload_type,
                                  std::uint64_t version) override;

  // Unix seconds of the last successful revocation check; 0 = never.
  std::int64_t last_revocation_check() const noexcept;
  // Rejects negative, decreasing, or > (2^53 - 1) timestamps.
  qcore::result<void> record_revocation_check(std::int64_t unix_seconds);

 private:
  qcore::result<void> reload_and_merge_locked();
  qcore::result<void> persist_locked() const;

  mutable std::mutex mutex_;
  std::filesystem::path path_;
  std::map<std::string, std::uint64_t, std::less<>> versions_;
  std::int64_t last_revocation_check_ = 0;
};

}  // namespace qcore::storage
