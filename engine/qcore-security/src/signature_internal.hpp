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

// SEC-05 key-list verification: the signature must verify under at
// least one accepted key that is not revoked. All-zero entries in
// either list are ignored (unfilled ceremony slots). Fails closed
// with kSecurityNotConfigured when no usable accepted key remains.
qcore::result<void> verify_payload_with_keys(
    const signed_payload_request& request,
    std::span<const ed25519_public_key> accepted_keys,
    std::span<const ed25519_public_key> revoked_keys,
    const rollback_guard& guard);

qcore::result<void> verify_and_commit_with_keys(
    const signed_payload_request& request,
    std::span<const ed25519_public_key> accepted_keys,
    std::span<const ed25519_public_key> revoked_keys,
    rollback_guard& guard,
    const std::function<qcore::result<void>()>& apply_fn);

// SEC-05 revocation verification: payload_type must be "revocation"
// and the signature must verify under the revocation key alone — a
// signing-key signature on a revocation payload is rejected.
qcore::result<void> verify_revocation_with_key(
    const signed_payload_request& request,
    const ed25519_public_key& revocation_key, const rollback_guard& guard);

}  // namespace qcore::security::detail
