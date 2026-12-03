// qcore::storage::instance_lock — single-instance guard (Phase 05 PR 3,
// decision D3: LockFileEx / flock on a lock file in the secured data
// directory).
//
// The lock is held by the open file handle for the process lifetime; the
// OS releases it on process exit (including crashes), so a crashed
// instance never blocks the next start. The lock file records the holder
// pid for diagnostics. Pure C++20 public header.
#pragma once

#include <cstdint>
#include <filesystem>

#include "qcore/result.hpp"
#include "qcore/security/process_hardening.hpp"

namespace qcore::storage {

class instance_lock {
 public:
  instance_lock() noexcept = default;
  ~instance_lock() noexcept;

  instance_lock(const instance_lock&) = delete;
  instance_lock& operator=(const instance_lock&) = delete;

  instance_lock(instance_lock&& other) noexcept;
  instance_lock& operator=(instance_lock&& other) noexcept;

  // Opens/creates `lock_file` and takes the exclusive lock without
  // blocking. Returns kStorageAlreadyRunning when another live process
  // holds it. The parent directory must exist and should already be
  // secured (qcore::security::secure_data_directory).
  static qcore::result<instance_lock> acquire(
      const std::filesystem::path& lock_file);

  bool held() const noexcept { return static_cast<bool>(handle_); }

  // Releases the lock explicitly (the destructor does the same).
  void release() noexcept;

 private:
  explicit instance_lock(qcore::security::unique_file_handle handle) noexcept;

  qcore::security::unique_file_handle handle_;
};

}  // namespace qcore::storage
