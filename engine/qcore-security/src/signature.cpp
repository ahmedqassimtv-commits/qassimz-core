// Ed25519 detached signature verification (libsodium) + domain separation +
// rollback guard (Phase 05 PR 2, decision D1 + amendment 5).
#include "qcore/security/signature.hpp"

#include <sodium.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/security/errors.hpp"
#include "signature_internal.hpp"

namespace qcore::security {
namespace {

static_assert(kEd25519PublicKeyBytes == crypto_sign_PUBLICKEYBYTES,
              "kEd25519PublicKeyBytes must match libsodium");
static_assert(kEd25519SignatureBytes == crypto_sign_BYTES,
              "kEd25519SignatureBytes must match libsodium");

// Production pinned Ed25519 public key (key-ceremony placeholder).
// Remains all-zero (fail-closed -> kSecurityNotConfigured) until the owner
// generates the production keypair offline and embeds ONLY the 32-byte public
// key here. Never replace this with a test key.
constexpr ed25519_public_key kProductionPinnedPublicKey{};

bool is_all_zero(const ed25519_public_key& key) noexcept {
  std::uint8_t acc = 0;
  for (const std::uint8_t byte : key) {
    acc |= byte;
  }
  return acc == 0U;
}

bool ensure_sodium_initialized() noexcept {
  static std::once_flag init_once;
  static bool init_ok = false;
  std::call_once(init_once, [] { init_ok = (::sodium_init() >= 0); });
  return init_ok;
}

bool is_valid_payload_type(std::string_view payload_type) noexcept {
  constexpr std::size_t kMaxPayloadTypeBytes = 64;
  if (payload_type.empty() || payload_type.size() > kMaxPayloadTypeBytes) {
    return false;
  }
  for (const char ch : payload_type) {
    const bool is_lower = (ch >= 'a' && ch <= 'z');
    const bool is_digit = (ch >= '0' && ch <= '9');
    const bool is_punct = (ch == '.' || ch == '_' || ch == '-');
    if (!is_lower && !is_digit && !is_punct) {
      return false;
    }
  }
  return true;
}

qcore::error sig_error(int code, const char* message) {
  return qcore::make_error(code, message, "qcore.security");
}

qcore::result<void> verify_signature_only(
    const signed_payload_request& request,
    const ed25519_public_key& public_key) {
  if (is_all_zero(public_key)) {
    return qcore::result<void>::err(sig_error(
        errors::kSecurityNotConfigured,
        "Ed25519 public key is not configured (fail-closed)"));
  }
  if (!is_valid_payload_type(request.payload_type)) {
    return qcore::result<void>::err(sig_error(
        qcore::errors::kInvalidArgument, "invalid payload_type identifier"));
  }
  if (request.version == 0ULL) {
    return qcore::result<void>::err(sig_error(
        errors::kSecurityRollbackRejected, "payload version must be > 0"));
  }
  if (request.signature.size() != kEd25519SignatureBytes) {
    return qcore::result<void>::err(sig_error(
        errors::kSecuritySignatureInvalid,
        "Ed25519 signature must be exactly 64 bytes"));
  }
  if (!ensure_sodium_initialized()) {
    return qcore::result<void>::err(sig_error(
        errors::kSecurityCryptoFailed, "libsodium initialization failed"));
  }

  auto transcript_res = detail::build_signed_transcript(
      request.payload_type, request.version, request.payload);
  if (!transcript_res.has_value()) {
    return qcore::result<void>::err(transcript_res.error());
  }
  const std::vector<std::uint8_t> transcript =
      std::move(transcript_res).take_value();

  const int verified = ::crypto_sign_verify_detached(
      request.signature.data(), transcript.data(),
      static_cast<unsigned long long>(transcript.size()), public_key.data());
  if (verified != 0) {
    return qcore::result<void>::err(sig_error(
        errors::kSecuritySignatureInvalid,
        "Ed25519 signature verification failed"));
  }
  return qcore::result<void>::ok();
}

}  // namespace

qcore::result<std::uint64_t> in_memory_rollback_guard::highest_seen(
    std::string_view payload_type) const {
  if (!is_valid_payload_type(payload_type)) {
    return qcore::result<std::uint64_t>::err(sig_error(
        qcore::errors::kInvalidArgument, "invalid payload_type identifier"));
  }
  const std::lock_guard<std::mutex> lock(mutex_);
  const auto it = versions_.find(payload_type);
  if (it == versions_.end()) {
    return qcore::result<std::uint64_t>::ok(0ULL);
  }
  return qcore::result<std::uint64_t>::ok(it->second);
}

qcore::result<void> in_memory_rollback_guard::record_seen(
    std::string_view payload_type, std::uint64_t version) {
  if (!is_valid_payload_type(payload_type)) {
    return qcore::result<void>::err(sig_error(
        qcore::errors::kInvalidArgument, "invalid payload_type identifier"));
  }
  if (version == 0ULL) {
    return qcore::result<void>::err(sig_error(
        errors::kSecurityRollbackRejected, "payload version must be > 0"));
  }
  const std::lock_guard<std::mutex> lock(mutex_);
  const auto it = versions_.find(payload_type);
  if (it != versions_.end() && version <= it->second) {
    return qcore::result<void>::err(sig_error(
        errors::kSecurityRollbackRejected,
        "payload version is not greater than highest_seen"));
  }
  if (it != versions_.end()) {
    it->second = version;
  } else {
    versions_.emplace(std::string(payload_type), version);
  }
  return qcore::result<void>::ok();
}

namespace detail {

qcore::result<std::vector<std::uint8_t>> build_signed_transcript(
    std::string_view payload_type, std::uint64_t version,
    std::span<const std::uint8_t> payload) {
  if (!is_valid_payload_type(payload_type)) {
    return qcore::result<std::vector<std::uint8_t>>::err(sig_error(
        qcore::errors::kInvalidArgument, "invalid payload_type identifier"));
  }
  constexpr std::string_view kPrefix = "QASSIMZ/";
  constexpr std::string_view kSuffix = "/v1";

  std::vector<std::uint8_t> transcript;
  transcript.reserve(kPrefix.size() + payload_type.size() + kSuffix.size() +
                     1U + sizeof(std::uint64_t) + payload.size());
  for (const char ch : kPrefix) {
    transcript.push_back(static_cast<std::uint8_t>(ch));
  }
  for (const char ch : payload_type) {
    transcript.push_back(static_cast<std::uint8_t>(ch));
  }
  for (const char ch : kSuffix) {
    transcript.push_back(static_cast<std::uint8_t>(ch));
  }
  // NUL separator terminates the domain string unambiguously.
  transcript.push_back(0U);
  // 8-byte little-endian version bound directly into the signed transcript so
  // a valid signature cannot be replayed under a forged version number.
  for (unsigned int shift = 0; shift < 64U; shift += 8U) {
    transcript.push_back(
        static_cast<std::uint8_t>((version >> shift) & 0xFFULL));
  }
  transcript.insert(transcript.end(), payload.begin(), payload.end());
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(transcript));
}

qcore::result<void> verify_payload_with_key(
    const signed_payload_request& request,
    const ed25519_public_key& public_key, const rollback_guard& guard) {
  auto sig_ok = verify_signature_only(request, public_key);
  if (!sig_ok.has_value()) {
    return sig_ok;
  }
  const auto seen = guard.highest_seen(request.payload_type);
  if (!seen.has_value()) {
    return qcore::result<void>::err(seen.error());
  }
  if (request.version <= seen.value()) {
    return qcore::result<void>::err(sig_error(
        errors::kSecurityRollbackRejected,
        "signed payload version rejected by rollback guard"));
  }
  return qcore::result<void>::ok();
}

qcore::result<void> verify_and_commit_with_key(
    const signed_payload_request& request,
    const ed25519_public_key& public_key, rollback_guard& guard,
    const std::function<qcore::result<void>()>& apply_fn) {
  if (!apply_fn) {
    return qcore::result<void>::err(sig_error(
        qcore::errors::kInvalidArgument, "apply_fn must not be empty"));
  }
  auto sig_ok = verify_signature_only(request, public_key);
  if (!sig_ok.has_value()) {
    return sig_ok;
  }
  // Amendment 5 & SEC-06: atomically check monotonicity and persist
  // highest_seen BEFORE applying/using the payload. Relying on a single
  // locked record_seen() eliminates the TOCTOU window between separate
  // highest_seen() and record_seen() calls across concurrent threads.
  auto recorded = guard.record_seen(request.payload_type, request.version);
  if (!recorded.has_value()) {
    return recorded;
  }
  return apply_fn();
}

}  // namespace detail

bool is_production_signing_key_configured() noexcept {
  return !is_all_zero(kProductionPinnedPublicKey);
}

qcore::result<void> verify_pinned_payload(const signed_payload_request& request,
                                          const rollback_guard& guard) {
  if (!is_production_signing_key_configured()) {
    return qcore::result<void>::err(sig_error(
        errors::kSecurityNotConfigured,
        "production Ed25519 pinned public key is not configured"));
  }
  return detail::verify_payload_with_key(request, kProductionPinnedPublicKey,
                                         guard);
}

qcore::result<void> verify_and_commit_pinned_payload(
    const signed_payload_request& request, rollback_guard& guard,
    const std::function<qcore::result<void>()>& apply_fn) {
  if (!is_production_signing_key_configured()) {
    return qcore::result<void>::err(sig_error(
        errors::kSecurityNotConfigured,
        "production Ed25519 pinned public key is not configured"));
  }
  return detail::verify_and_commit_with_key(request, kProductionPinnedPublicKey,
                                            guard, apply_fn);
}

}  // namespace qcore::security
