// Test-only fake I/O backend for deterministic fault injection
// (Phase 05 PR 3). Lives in the test target only (QASSIMZ_TESTING); the
// production seam is src/io_backend.hpp with no test hooks.
//
// The fake delegates to the real default backend and injects scripted
// failures: partial writes, disk-full, and sharing violations. Sleeps are
// recorded, never performed, so retry tests run instantly.
#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "io_backend.hpp"
#include "qcore/error.hpp"
#include "qcore/storage/errors.hpp"

namespace qcore::storage::tests {

class fake_io_backend final : public detail::io_backend {
 public:
  // --- fault script -------------------------------------------------------
  // write_all fails after writing this many bytes (-1 = never).
  std::int64_t fail_write_after_bytes = -1;
  int write_failure_code = errors::kStorageDiskFull;
  // flush() fails with this code when >= 0.
  int flush_failure_code = -1;
  // replace() fails with kStorageSharingViolation this many times first.
  int sharing_violations_before_success = 0;
  // replace() always fails with this code when >= 0 (after sharing script).
  int replace_failure_code = -1;
  // replace() fails with replace_failure_code this many times, then
  // succeeds; -1 (default) = always fail when replace_failure_code >= 0.
  int replace_failures_before_success = -1;
  // try_lock() reports contention when true.
  bool lock_contended = false;
  // try_lock() reports contention this many times, then delegates
  // to the real backend (retry-sequence assertions, Step 4.5a).
  int lock_failures_before_success = 0;
  // remove() fails for this exact path when set.
  std::filesystem::path fail_remove_for;
  // F-11: read_all() fails with this code when >= 0.
  int read_failure_code = -1;
  // D-37: create_new "collides" this many times first: the file is
  // created on disk (a stale temp occupying the name) and an error
  // is returned, exercising the bounded retry.
  int create_new_collisions = 0;
  // F-04: like create_new_collisions, but the colliding temp is
  // NEVER created on the real filesystem — occupancy exists only
  // in this fake's exists() answer. A collision check that bypasses
  // the backend (std::filesystem::exists) sees nothing and gives up.
  int virtual_collisions = 0;
  std::vector<std::filesystem::path> virtual_files;

  // --- observations -------------------------------------------------------
  int replace_attempts = 0;
  int lock_attempts = 0;
  int read_calls = 0;
  std::vector<int> sleeps_ms;
  std::vector<std::filesystem::path> removed;

  qcore::result<qcore::security::unique_file_handle> create_new(
      const std::filesystem::path& path) override {
    if (virtual_collisions > 0) {
      --virtual_collisions;
      virtual_files.push_back(path);
      return qcore::result<qcore::security::unique_file_handle>::err(
          qcore::error{errors::kStorageIoFailed,
                       "open temp file: File exists", "storage.test_fake"});
    }
    if (create_new_collisions > 0) {
      --create_new_collisions;
      auto occupied = real().create_new(path);
      if (occupied.has_value()) {
        auto handle = std::move(occupied).take_value();
        (void)real().close(handle);
      }
      return qcore::result<qcore::security::unique_file_handle>::err(
          qcore::error{errors::kStorageIoFailed,
                       "open temp file: File exists", "storage.test_fake"});
    }
    return real().create_new(path);
  }

  qcore::result<qcore::security::unique_file_handle> open_append(
      const std::filesystem::path& path) override {
    return real().open_append(path);
  }

  qcore::result<qcore::security::unique_file_handle> open_read_write(
      const std::filesystem::path& path) override {
    return real().open_read_write(path);
  }

  qcore::result<qcore::security::unique_file_handle> open_lock_file(
      const std::filesystem::path& path) override {
    return real().open_lock_file(path);
  }

  qcore::result<void> try_lock(
      const qcore::security::unique_file_handle& handle) override {
    ++lock_attempts;
    if (lock_failures_before_success > 0) {
      --lock_failures_before_success;
      return qcore::result<void>::err(qcore::error{
          errors::kStorageAlreadyRunning, "injected lock contention",
          "storage.test_fake"});
    }
    if (lock_contended) {
      return qcore::result<void>::err(qcore::error{
          errors::kStorageAlreadyRunning, "injected lock contention",
          "storage.test_fake"});
    }
    return real().try_lock(handle);
  }

  qcore::result<void> unlock(
      const qcore::security::unique_file_handle& handle) override {
    return real().unlock(handle);
  }

  qcore::result<void> truncate(
      const qcore::security::unique_file_handle& handle,
      std::uint64_t size) override {
    return real().truncate(handle, size);
  }

  qcore::result<void> write_all(
      const qcore::security::unique_file_handle& handle,
      std::span<const std::uint8_t> data) override {
    if (fail_write_after_bytes >= 0 &&
        static_cast<std::int64_t>(data.size()) > fail_write_after_bytes) {
      const auto partial =
          data.first(static_cast<std::size_t>(fail_write_after_bytes));
      auto written = real().write_all(handle, partial);
      if (!written.has_value()) {
        return written;
      }
      return qcore::result<void>::err(qcore::error{
          write_failure_code, "injected write failure", "storage.test_fake"});
    }
    return real().write_all(handle, data);
  }

  qcore::result<void> flush(
      const qcore::security::unique_file_handle& handle) override {
    if (flush_failure_code >= 0) {
      return qcore::result<void>::err(qcore::error{
          flush_failure_code, "injected flush failure", "storage.test_fake"});
    }
    return real().flush(handle);
  }

  qcore::result<void> close(
      qcore::security::unique_file_handle& handle) override {
    return real().close(handle);
  }

  qcore::result<void> replace(const std::filesystem::path& temp,
                              const std::filesystem::path& target) override {
    ++replace_attempts;
    if (sharing_violations_before_success > 0) {
      --sharing_violations_before_success;
      return qcore::result<void>::err(qcore::error{
          errors::kStorageSharingViolation, "injected sharing violation",
          "storage.test_fake"});
    }
    if (replace_failure_code >= 0 &&
        (replace_failures_before_success < 0 ||
         replace_failures_before_success > 0)) {
      if (replace_failures_before_success > 0) {
        --replace_failures_before_success;
      }
      return qcore::result<void>::err(qcore::error{
          replace_failure_code, "injected replace failure",
          "storage.test_fake"});
    }
    return real().replace(temp, target);
  }

  qcore::result<bool> exists(const std::filesystem::path& path) override {
    for (const auto& virtual_file : virtual_files) {
      if (virtual_file == path) {
        return qcore::result<bool>::ok(true);
      }
    }
    return real().exists(path);
  }

  qcore::result<std::vector<std::uint8_t>> read_all(
      const std::filesystem::path& path) override {
    ++read_calls;
    if (read_failure_code >= 0) {
      return qcore::result<std::vector<std::uint8_t>>::err(qcore::error{
          read_failure_code, "injected read failure", "storage.test_fake"});
    }
    return real().read_all(path);
  }

  qcore::result<void> remove(const std::filesystem::path& path) override {
    removed.push_back(path);
    if (path == fail_remove_for) {
      return qcore::result<void>::err(qcore::error{
          errors::kStorageSharingViolation, "injected remove failure",
          "storage.test_fake"});
    }
    return real().remove(path);
  }

  qcore::result<std::vector<std::filesystem::path>> list_files(
      const std::filesystem::path& directory) override {
    return real().list_files(directory);
  }

  std::uint32_t process_id() override { return 4242; }

  void sleep_ms(int ms) override { sleeps_ms.push_back(ms); }

 private:
  detail::io_backend& real() { return detail::default_io_backend(); }
};

}  // namespace qcore::storage::tests
