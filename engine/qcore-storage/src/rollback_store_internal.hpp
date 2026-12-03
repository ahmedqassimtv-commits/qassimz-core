// qcore::storage internal test seams for persistent_rollback_guard
// (SEC-05, SEC-06, SEC-14).
//
// Internal to engine/qcore-storage/src/ — never installed and never included
// from public headers. Production code uses default_zero_fn (secure_zero) and
// default DPAPI protect/unprotect; qcore-storage-tests may install scoped
// overrides to count memory-zeroing calls and exercise persistent round-trips
// and multi-thread/multi-instance concurrency on headless Linux builds.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "qcore/result.hpp"
#include "qcore/security/secret_buffer.hpp"

namespace qcore::storage::detail {

using rollback_zero_fn = void (*)(void*, std::size_t) noexcept;
using rollback_protect_fn = qcore::result<std::vector<std::uint8_t>> (*)(
    std::span<const std::uint8_t>);
using rollback_unprotect_fn = qcore::result<qcore::security::secret_buffer> (*)(
    std::span<const std::uint8_t>);

struct rollback_store_hooks {
  rollback_zero_fn zero_fn = nullptr;
  rollback_protect_fn protect_fn = nullptr;
  rollback_unprotect_fn unprotect_fn = nullptr;
};

rollback_store_hooks get_rollback_store_hooks() noexcept;
void set_rollback_store_hooks(rollback_store_hooks hooks) noexcept;

class scoped_rollback_store_hooks {
 public:
  explicit scoped_rollback_store_hooks(rollback_store_hooks hooks) noexcept
      : previous_(get_rollback_store_hooks()) {
    set_rollback_store_hooks(hooks);
  }
  ~scoped_rollback_store_hooks() noexcept {
    set_rollback_store_hooks(previous_);
  }

  scoped_rollback_store_hooks(const scoped_rollback_store_hooks&) = delete;
  scoped_rollback_store_hooks& operator=(const scoped_rollback_store_hooks&) =
      delete;
  scoped_rollback_store_hooks(scoped_rollback_store_hooks&&) = delete;
  scoped_rollback_store_hooks& operator=(scoped_rollback_store_hooks&&) =
      delete;

 private:
  rollback_store_hooks previous_;
};

}  // namespace qcore::storage::detail
