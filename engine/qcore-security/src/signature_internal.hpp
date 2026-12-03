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

}  // namespace qcore::security::detail
