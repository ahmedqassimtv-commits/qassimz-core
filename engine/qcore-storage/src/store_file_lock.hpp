// engine/qcore-storage/src/store_file_lock.hpp — detail seam for the
// rollback store's scoped cross-process file lock (Phase 06 Step 4,
// item 4.5a). Internal header only: no public API change. The seam
// exists so tests can substitute a fake io_backend and assert the
// lock-retry sequence (attempt count, sleep per attempt, named
// error at exhaustion) instead of timing real sleeps; the
// production default is the real backend, unchanged.
#pragma once

#include <filesystem>

#include "io_backend.hpp"
#include "qcore/result.hpp"
#include "qcore/security/process_hardening.hpp"

namespace qcore::storage::detail {

// Scoped advisory cross-process lock on <store_path>.lock using
// io_backend so concurrent processes or separate
// persistent_rollback_guard instances on the same file serialize
// reload -> merge -> atomic persist without losing updates
// (SEC-05, SEC-06).
class store_file_lock {
 public:
  store_file_lock() noexcept = default;
  store_file_lock(const store_file_lock&) = delete;
  store_file_lock& operator=(const store_file_lock&) = delete;

  store_file_lock(store_file_lock&& other) noexcept
      : handle_(std::move(other.handle_)), backend_(other.backend_) {
    other.backend_ = nullptr;
  }

  store_file_lock& operator=(store_file_lock&& other) noexcept {
    if (this != &other) {
      release();
      handle_ = std::move(other.handle_);
      backend_ = other.backend_;
      other.backend_ = nullptr;
    }
    return *this;
  }

  ~store_file_lock() noexcept { release(); }

  // Production entry point: the real default backend.
  static qcore::result<store_file_lock> acquire(
      const std::filesystem::path& store_path);

  // Test seam: same acquire/retry sequence through an injected
  // backend. The backend must outlive the returned lock (release
  // unlocks/closes through it).
  static qcore::result<store_file_lock> acquire(
      const std::filesystem::path& store_path, io_backend& backend);

 private:
  void release() noexcept;

  qcore::security::unique_file_handle handle_;
  io_backend* backend_ = nullptr;
};

}  // namespace qcore::storage::detail
