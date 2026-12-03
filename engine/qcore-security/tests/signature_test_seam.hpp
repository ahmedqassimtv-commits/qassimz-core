// Test-only Ed25519 keypair + signing seam (Phase 05 PR 2).
// Isolated under QASSIMZ_TESTING in tests/; never installed or included by
// production translation units.
#pragma once

#ifndef QASSIMZ_TESTING
#error "signature_test_seam.hpp may only be included in test targets (QASSIMZ_TESTING)"
#endif

#include <sodium.h>

#include <array>
#include <cstdint>
#include <functional>
#include <span>
#include <string_view>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/result.hpp"
#include "qcore/security/secret_buffer.hpp"
#include "qcore/security/signature.hpp"
#include "signature_internal.hpp"

namespace qcore::security::testing {

struct test_keypair {
  ed25519_public_key public_key{};
  std::array<std::uint8_t, crypto_sign_SECRETKEYBYTES> secret_key{};

  ~test_keypair() noexcept {
    secure_zero(secret_key.data(), secret_key.size());
  }
  test_keypair() noexcept = default;
  test_keypair(const test_keypair&) = delete;
  test_keypair& operator=(const test_keypair&) = delete;
  test_keypair(test_keypair&&) = delete;
  test_keypair& operator=(test_keypair&&) = delete;
};

inline bool generate_test_keypair(test_keypair& out) noexcept {
  if (::sodium_init() < 0) {
    return false;
  }
  return ::crypto_sign_keypair(out.public_key.data(), out.secret_key.data()) ==
         0;
}

inline qcore::result<ed25519_signature> sign_test_payload(
    const test_keypair& keys, std::string_view payload_type,
    std::uint64_t version, std::span<const std::uint8_t> payload) {
  auto transcript_res =
      detail::build_signed_transcript(payload_type, version, payload);
  if (!transcript_res.has_value()) {
    return qcore::result<ed25519_signature>::err(transcript_res.error());
  }
  const std::vector<std::uint8_t> transcript =
      std::move(transcript_res).take_value();
  ed25519_signature sig{};
  unsigned long long sig_len = 0;
  if (::crypto_sign_detached(sig.data(), &sig_len, transcript.data(),
                             static_cast<unsigned long long>(transcript.size()),
                             keys.secret_key.data()) != 0 ||
      sig_len != kEd25519SignatureBytes) {
    return qcore::result<ed25519_signature>::err(qcore::make_error(
        qcore::errors::kInternal, "test Ed25519 signing failed",
        "qcore.security.test"));
  }
  return qcore::result<ed25519_signature>::ok(sig);
}

inline qcore::result<void> verify_payload_with_test_key(
    const signed_payload_request& request, const ed25519_public_key& key,
    const rollback_guard& guard) {
  return detail::verify_payload_with_key(request, key, guard);
}

inline qcore::result<void> verify_and_commit_with_test_key(
    const signed_payload_request& request, const ed25519_public_key& key,
    rollback_guard& guard,
    const std::function<qcore::result<void>()>& apply_fn) {
  return detail::verify_and_commit_with_key(request, key, guard, apply_fn);
}

}  // namespace qcore::security::testing
