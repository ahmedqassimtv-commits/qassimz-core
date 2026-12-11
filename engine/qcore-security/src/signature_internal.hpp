// Internal Ed25519 verification helpers (lives in src/, never in public
// include/ headers). Production callers only use verify_pinned_payload() /
// verify_and_commit_pinned_payload(); unit tests include this via
// tests/signature_test_seam.hpp under QASSIMZ_TESTING.
#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <vector>

#include "qcore/result.hpp"
#include "qcore/security/signature.hpp"
#include "qcore/security/authenticode.hpp"

namespace qcore::security::detail {

// Builds the domain-separated signed transcript:
//   "QASSIMZ/<payload_type>/v1\0" || version_le64 || payload
qcore::result<std::vector<std::uint8_t>> build_signed_transcript(
    std::string_view payload_type, std::uint64_t version,
    std::span<const std::uint8_t> payload);

qcore::result<void> verify_payload_with_key(
    const signed_payload_request& request,
    const ed25519_public_key& public_key, const rollback_guard& guard);

qcore::result<void> verify_and_commit_with_key(
    const signed_payload_request& request,
    const ed25519_public_key& public_key, rollback_guard& guard,
    const std::function<qcore::result<void>()>& apply_fn);

// SEC-05 key lists, bundled so the two same-typed spans cannot be
// swapped at a call site. All-zero entries in either list are
// ignored (unfilled ceremony slots).
struct key_lists {
  std::span<const ed25519_public_key> accepted;
  std::span<const ed25519_public_key> revoked;
};

// The signature must verify under at least one accepted key that is
// not revoked. Fails closed with kSecurityNotConfigured when no
// usable accepted key remains, kSecurityKeyRevoked when every
// accepted key is revoked.
qcore::result<void> verify_payload_with_keys(
    const signed_payload_request& request, const key_lists& keys,
    const rollback_guard& guard);

qcore::result<void> verify_and_commit_with_keys(
    const signed_payload_request& request, const key_lists& keys,
    rollback_guard& guard,
    const std::function<qcore::result<void>()>& apply_fn);

// SEC-05 revocation verification: payload_type must be "revocation"
// and the signature must verify under the revocation key alone — a
// signing-key signature on a revocation payload is rejected.
qcore::result<void> verify_revocation_with_key(
    const signed_payload_request& request,
    const ed25519_public_key& revocation_key, const rollback_guard& guard);
key_lists production_key_lists() noexcept;

qcore::result<void> ingest_revocation_with_key(
    const signed_payload_request& request,
    const ed25519_public_key& revocation_key, rollback_guard& guard,
    revocation_state_store& store, std::int64_t now_utc);

qcore::result<void> verify_payload_with_keys_and_revocation(
    const signed_payload_request& request, const key_lists& keys,
    const rollback_guard& guard, const revocation_state_store& store,
    std::int64_t now_utc);

qcore::result<void> verify_and_commit_with_keys_and_revocation(
    const signed_payload_request& request, const key_lists& keys,
    rollback_guard& guard, const revocation_state_store& store,
    std::int64_t now_utc,
    const std::function<qcore::result<void>()>& apply_fn);

}  // namespace qcore::security::detail
