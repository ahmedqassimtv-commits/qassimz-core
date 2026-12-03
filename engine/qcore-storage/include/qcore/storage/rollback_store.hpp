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
// (validated identifier shape), never free text. A missing file means
// first run (empty state); a DPAPI or parse failure is fail-closed
// (kStorageCorrupt), never a silent reinitialization.
//
// Ordering (amendment 5): record_seen persists BEFORE returning success,
// so verify_and_commit_pinned_payload's persist-before-apply order holds
// across crashes. record_revocation_check rejects timestamps older than
// the stored one, so a clock moving backwards cannot extend the offline
// window.
//
// Threading: confined to a single thread, like database.
//
// Pure C++20 public header: no <windows.h>, no vendor types.
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <string>

#include "qcore/result.hpp"
#include "qcore/security/signature.hpp"

namespace qcore::storage {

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
  // <data-dir>/rollback-state.qsec). Missing file = first run.
  static qcore::result<std::unique_ptr<persistent_rollback_guard>> open(
      const std::filesystem::path& path);

  qcore::result<std::uint64_t> highest_seen(
      std::string_view payload_type) const override;
  // Rejects non-increasing versions with kSecurityRollbackRejected.
  qcore::result<void> record_seen(std::string_view payload_type,
                                  std::uint64_t version) override;

  // Unix seconds of the last successful revocation check; 0 = never.
  std::int64_t last_revocation_check() const noexcept {
    return last_revocation_check_;
  }
  // Rejects timestamps older than the stored one.
  qcore::result<void> record_revocation_check(std::int64_t unix_seconds);

 private:
  qcore::result<void> persist() const;

  std::filesystem::path path_;
  std::map<std::string, std::uint64_t, std::less<>> versions_;
  std::int64_t last_revocation_check_ = 0;
};

}  // namespace qcore::storage
