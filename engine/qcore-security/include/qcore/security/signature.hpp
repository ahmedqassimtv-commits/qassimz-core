// qcore::security::signature — Ed25519 detached signature verification with
// domain separation and rollback guard (Phase 05 PR 2, D1 + amendment 5).
//
// Security invariants:
//   * Public header is pure C++20: no <sodium.h>, no vendor types.
//   * Signed transcript binds BOTH the domain prefix ("QASSIMZ/<type>/v1\0")
//     AND the 8-byte little-endian version before the payload bytes.
//   * Production pinned public keys live in src/signature.cpp as an
//     accepted-key list (SEC-05): slot 0 holds the pinned production
//     Ed25519 public key (offline key ceremony completed 2026-12-04)
//     and slot 1 stays all-zero, reserved for rotation overlap.
//     verify_pinned_payload() fails closed with
//     kSecurityNotConfigured only if every accepted slot were zero,
//     and never accepts test keys.
//     Rotation adds the new key to the list (overlap), then moves
//     the old key to the revoked list. A separate offline revocation
//     key authorizes revocation payloads; signing keys cannot.
//   * Amendment 5: verify_and_commit_pinned_payload() atomically checks and
//     persists highest_seen via rollback_guard::record_seen() BEFORE invoking
//     apply_fn(), preventing TOCTOU replay across concurrent callers.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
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
//
// Implementations MUST make record_seen() atomic with respect to monotonic
// version checking (check `version > highest_seen` and commit under lock) so
// concurrent verify_and_commit_pinned_payload() calls cannot both commit the
// same version.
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

  // Atomically verifies `version > highest_seen` and persists `version` as the
  // new highest seen version for `payload_type`. Version 0 is malformed
  // and must be rejected with kInvalidArgument (F-01); a genuine
  // non-increasing version above 0 must be rejected with
  // kSecurityRollbackRejected.
  virtual qcore::result<void> record_seen(std::string_view payload_type,
                                          std::uint64_t version) = 0;
};

// Thread-safe in-memory rollback guard (protected by an internal mutex).
// Intended for ephemeral/test use; production callers requiring crash and
// restart persistence must use qcore::storage::persistent_rollback_guard.
class in_memory_rollback_guard final : public rollback_guard {
 public:
  qcore::result<std::uint64_t> highest_seen(
      std::string_view payload_type) const override;
  qcore::result<void> record_seen(std::string_view payload_type,
                                  std::uint64_t version) override;

 private:
  mutable std::mutex mutex_;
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

// Returns true once the offline revocation public key (SEC-05) has
// been embedded in src/signature.cpp via the key ceremony.
bool is_revocation_key_configured() noexcept;

// Verifies a revocation payload (payload_type must be "revocation")
// against the pinned revocation key only — never against a signing
// key. Pure verification (does not mutate `guard`). Fails closed
// with kSecurityNotConfigured until the revocation key is embedded.
// The caller applies the revocation (moving the named key into the
// revoked list at the next release, or refusing it immediately in
// its own key store) only after this succeeds.
qcore::result<void> verify_revocation_payload(
    const signed_payload_request& request, const rollback_guard& guard);

// Verifies signature against the pinned production Ed25519 public key and
// checks `request.version > guard.highest_seen(request.payload_type)`.
// Pure verification (does not mutate `guard`). Fails closed with
// kSecurityNotConfigured until the production public key is configured.
qcore::result<void> verify_pinned_payload(const signed_payload_request& request,
                                          const rollback_guard& guard);

// Enforces amendment 5 ordering atomically:
//   1. Verify signature against the pinned production Ed25519 public key.
//   2. Atomically check monotonicity and persist `request.version` via
//      `guard.record_seen()` (under the guard's lock) BEFORE invoking
//      `apply_fn()`.
//   3. Invoke `apply_fn()` only if step 2 succeeded.
qcore::result<void> verify_and_commit_pinned_payload(
    const signed_payload_request& request, rollback_guard& guard,
    const std::function<qcore::result<void>()>& apply_fn);

}  // namespace qcore::security
