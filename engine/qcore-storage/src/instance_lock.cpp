// qcore::storage::instance_lock implementation (Phase 05 PR 3).
#include "qcore/storage/instance_lock.hpp"

#include <string>
#include <system_error>

#include "io_backend.hpp"
#include "qcore/error.hpp"
#include "qcore/security/errors.hpp"

namespace qcore::storage {

instance_lock::instance_lock(
    qcore::security::unique_file_handle handle) noexcept
    : handle_(std::move(handle)) {}

instance_lock::~instance_lock() noexcept { release(); }

instance_lock::instance_lock(instance_lock&& other) noexcept
    : handle_(std::move(other.handle_)) {}

instance_lock& instance_lock::operator=(instance_lock&& other) noexcept {
  if (this != &other) {
    release();
    handle_ = std::move(other.handle_);
  }
  return *this;
}

void instance_lock::release() noexcept {
  if (handle_) {
    try {
      (void)detail::default_io_backend().unlock(handle_);
      (void)detail::default_io_backend().close(handle_);
    } catch (...) {
      // Best-effort release in noexcept destructor/move.
      (void)0;
    }
  }
}

qcore::result<instance_lock> instance_lock::acquire(
    const std::filesystem::path& lock_file) {
  std::error_code ec;
  const auto status = std::filesystem::symlink_status(lock_file, ec);
  if (!ec && std::filesystem::is_symlink(status)) {
    return qcore::result<instance_lock>::err(qcore::error{
        qcore::security::errors::kSecurityReparsePointRejected,
        "lock file is a symlink or reparse point", "storage.instance_lock"});
  }
  auto& backend = detail::default_io_backend();
  auto opened = backend.open_lock_file(lock_file);
  if (!opened.has_value()) {
    return qcore::result<instance_lock>::err(opened.error());
  }
  qcore::security::unique_file_handle handle =
      std::move(opened).take_value();
  auto locked = backend.try_lock(handle);
  if (!locked.has_value()) {
    (void)backend.close(handle);
    return qcore::result<instance_lock>::err(locked.error());
  }
  // Diagnostic holder record (best effort — the lock is already held).
  // The lock handle is not append-mode, so truncate first: a shorter new
  // record must not leave residue from a previous holder's longer line.
  const std::string record =
      "pid=" + std::to_string(backend.process_id()) + "\n";
  (void)backend.truncate(handle, 0);
  (void)backend.write_all(
      handle, {reinterpret_cast<const std::uint8_t*>(record.data()),
               record.size()});
  (void)backend.flush(handle);
  return qcore::result<instance_lock>::ok(instance_lock(std::move(handle)));
}

}  // namespace qcore::storage
