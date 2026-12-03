// qcore::security::signature — Ed25519 detached signature verification with
// domain separation and rollback guard (Phase 05 PR 2, D1 + amendment 5).
//
// Security invariants:
//   * Public header is pure C++20: no <sodium.h>, no vendor types.
//   * Signed transcript binds BOTH the domain prefix ("QASSIMZ/<type>/v1\0")
//     AND the 8-byte little-endian version before the payload bytes.
//   * Production pinned public key lives in src/signature.cpp as an all-zero
//     sentinel until the owner's offline key ceremony; verify_pinned_payload()
//     fails closed with kSecurityNotConfigured and never accepts test keys.
//   * Amendment 5: verify_and_commit_pinned_payload() persists highest_seen
//     via rollback_guard::record_seen() BEFORE invoking apply_fn().
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <span>
#include <string>
#include <string_view>

#include "qcore/result.hpp"

namespace qcore::security {

inline constexpr std::size_t kEd25519PublicKeyBytes = 32;
inline constexpr std::size_t kEd25519SignatureBytes = 64;

using ed25519_public_key = std::array<std::uint8_t, kEd25519PublicKeyBytes>;
using ed25519_signature = std::array<std::uint8_t, kEd25519SignatureBytes>;

// Monotonic per-payload-type version store (in-memory in PR 2; DPAPI-protected
// persistent file implementation added in PR 4).
class rollback_guard {
 public:
  rollback_guard() = default;
  rollback_guard(const rollback_guard&) = delete;
  rollback_guard& operator=(const rollback_guard&) = delete;
  rollback_guard(rollback_guard&&) = delete;
  rollback_guard& operator=(rollback_guard&&) = delete;
  virtual ~rollback_guard() = default;

  // Returns the highest committed version for `payload_type` (0 if never seen).
  virtual qcore::result<std::uint64_t> highest_seen(
      std::string_view payload_type) const = 0;

  // Persists `version` as the new highest seen version for `payload_type`.
  // Must reject non-increasing versions with kSecurityRollbackRejected.
  virtual qcore::result<void> record_seen(std::string_view payload_type,
                                          std::uint64_t version) = 0;
};

class in_memory_rollback_guard final : public rollback_guard {
 public:
  qcore::result<std::uint64_t> highest_seen(
      std::string_view payload_type) const override;
  qcore::result<void> record_seen(std::string_view payload_type,
                                  std::uint64_t version) override;

 private:
  std::map<std::string, std::uint64_t, std::less<>> versions_;
};

// Named request struct (prevents swappable span/string_view parameters).
struct signed_payload_request {
  std::string_view payload_type;
  std::span<const std::uint8_t> payload;
  std::span<const std::uint8_t> signature;
  std::uint64_t version = 0;
};

// Returns true once a non-zero production Ed25519 public key has been embedded
// in src/signature.cpp via the offline key ceremony.
bool is_production_signing_key_configured() noexcept;

// Verifies signature against the pinned production Ed25519 public key and
// checks `request.version > guard.highest_seen(request.payload_type)`.
// Pure verification (does not mutate `guard`). Fails closed with
// kSecurityNotConfigured until the production public key is configured.
qcore::result<void> verify_pinned_payload(const signed_payload_request& request,
                                          const rollback_guard& guard);

// Enforces amendment 5 ordering:
//   1. Validates apply_fn is non-empty.
//   2. Verifies signature + version against the pinned production key.
//   3. Persists `request.version` via guard.record_seen() BEFORE apply_fn().
//   4. Invokes apply_fn(). A crash or failure inside apply_fn() leaves
//      highest_seen persisted so replay of `request.version` is rejected.
qcore::result<void> verify_and_commit_pinned_payload(
    const signed_payload_request& request, rollback_guard& guard,
    const std::function<qcore::result<void>()>& apply_fn);

}  // namespace qcore::security
