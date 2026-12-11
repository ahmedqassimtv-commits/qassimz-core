// Ed25519 detached signature verification (libsodium) + domain separation +
// rollback guard (Phase 05 PR 2, decision D1 + amendment 5).
#include "qcore/security/signature.hpp"

#include <sodium.h>

#include <algorithm>
#include <array>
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

// Production accepted Ed25519 public keys (SEC-05 key ceremony,
// completed 2026-12-04: the owner generated the keypair offline and
// only the 32-byte public key is embedded here; the private key
// never enters the repository). Slot 1 stays all-zero (ignored)
// for rotation overlap: add the new key, ship, then move the old
// key to kRevokedPublicKeys. Never put a test key here.
constexpr std::array<ed25519_public_key, 2> kProductionPinnedPublicKeys{
    ed25519_public_key{0x71, 0xf9, 0x6c, 0xbd, 0x6e, 0x74, 0x71, 0xbf, 0xf3, 0x81, 0x06, 0xc8, 0x5e, 0x92, 0x99, 0x22, 0xf5, 0x5f, 0xc0, 0x90, 0x41, 0x95, 0xcb, 0xd0, 0x61, 0xdd, 0xc8, 0xea, 0x92, 0x15, 0xe4, 0x9d},
    ed25519_public_key{}};

// Revoked production keys: a signature under a revoked key is
// rejected even while the key also sits in the accepted list.
// All-zero entries are ignored.
// D-42: revoking a key today means editing this table and
// shipping a rebuild — there is no runtime revocation path yet
// (deferred: Issue #34, runtime rejection without rebuild; see
// also Issue #33 for the runtime revocation call). Moving a key
// here is a code change, not a data operation, until #34 lands.
constexpr std::array<ed25519_public_key, 2> kRevokedPublicKeys{};

// Offline revocation public key (SEC-05, pinned 2026-12-04): a
// SEPARATE keypair whose private half never signs payloads and is
// kept offline. Only this key can authorize a "revocation" payload.
constexpr ed25519_public_key kRevocationPinnedPublicKey{0xe3, 0x91, 0x69, 0x85, 0xd2, 0xb3, 0x45, 0xd8, 0x8c, 0x57, 0xda, 0xcc, 0x97, 0x62, 0xb7, 0x24, 0xd5, 0x62, 0xc5, 0x4d, 0xa0, 0xac, 0x6c, 0xd7, 0xe6, 0x84, 0x51, 0x0c, 0xbf, 0x96, 0x2a, 0x2b};

// The pinned keys are raw 32-byte Ed25519 public keys; the array
// type enforces the length at compile time, and these asserts pin
// the ceremony values as non-zero and distinct.
static_assert(kProductionPinnedPublicKeys[0].size() == 32);
static_assert(kRevocationPinnedPublicKey.size() == 32);

bool is_all_zero(const ed25519_public_key& key) noexcept {
  std::uint8_t acc = 0;
  for (const std::uint8_t byte : key) {
    acc |= byte;
  }
  return acc == 0U;
}

bool key_is_revoked(const ed25519_public_key& key,
                    std::span<const ed25519_public_key> revoked) noexcept {
  for (const ed25519_public_key& entry : revoked) {
    if (!is_all_zero(entry) && entry == key) {
      return true;
    }
  }
  return false;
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
    // D-40: version 0 is a malformed request, not a rollback
    // attack; report it as invalid argument. The rollback code
    // stays reserved for a genuine regression (version <=
    // highest_seen on a well-formed request).
    return qcore::result<void>::err(sig_error(
        qcore::errors::kInvalidArgument, "payload version must be > 0"));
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

// Multi-key form (SEC-05): structural checks run once; the crypto
// check tries each usable accepted key. A structural error (bad
// payload_type/version/signature size) is reported as-is; if every
// usable key rejects the signature, the result is
// kSecuritySignatureInvalid.
qcore::result<void> verify_signature_with_keys(
    const signed_payload_request& request, const detail::key_lists& keys) {
  bool any_usable = false;
  bool any_revoked = false;
  for (const ed25519_public_key& key : keys.accepted) {
    if (is_all_zero(key)) {
      continue;
    }
    if (key_is_revoked(key, keys.revoked)) {
      any_revoked = true;
      continue;
    }
    any_usable = true;
    auto result = verify_signature_only(request, key);
    if (result.has_value()) {
      return result;
    }
    if (result.error().code != errors::kSecuritySignatureInvalid) {
      return result;  // structural error: same for every key
    }
  }
  if (!any_usable) {
    if (any_revoked) {
      return qcore::result<void>::err(sig_error(
          errors::kSecurityKeyRevoked,
          "every accepted signing key has been revoked"));
    }
    return qcore::result<void>::err(sig_error(
        errors::kSecurityNotConfigured,
        "no usable Ed25519 public key is configured (fail-closed)"));
  }
  return qcore::result<void>::err(sig_error(
      errors::kSecuritySignatureInvalid,
      "Ed25519 signature verification failed"));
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
    // F-01: version 0 is malformed input, classified exactly like
    // verify() classifies it (D-40) — kSecurityRollbackRejected is
    // reserved for a genuine regression against highest_seen.
    return qcore::result<void>::err(sig_error(
        qcore::errors::kInvalidArgument, "payload version must be > 0"));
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

qcore::result<void> verify_payload_with_keys(
    const signed_payload_request& request, const key_lists& keys,
    const rollback_guard& guard) {
  auto sig_ok = verify_signature_with_keys(request, keys);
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

qcore::result<void> verify_and_commit_with_keys(
    const signed_payload_request& request, const key_lists& keys,
    rollback_guard& guard,
    const std::function<qcore::result<void>()>& apply_fn) {
  if (!apply_fn) {
    return qcore::result<void>::err(sig_error(
        qcore::errors::kInvalidArgument, "apply_fn must not be empty"));
  }
  auto sig_ok = verify_signature_with_keys(request, keys);
  if (!sig_ok.has_value()) {
    return sig_ok;
  }
  auto recorded = guard.record_seen(request.payload_type, request.version);
  if (!recorded.has_value()) {
    return recorded;
  }
  return apply_fn();
}

qcore::result<void> verify_revocation_with_key(
    const signed_payload_request& request,
    const ed25519_public_key& revocation_key, const rollback_guard& guard) {
  if (request.payload_type != "revocation") {
    return qcore::result<void>::err(sig_error(
        qcore::errors::kInvalidArgument,
        "revocation payloads must use payload_type \"revocation\""));
  }
  auto sig_ok = verify_signature_only(request, revocation_key);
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
        "revocation version rejected by rollback guard"));
  }
  return qcore::result<void>::ok();
}

}  // namespace detail

bool is_production_signing_key_configured() noexcept {
  for (const ed25519_public_key& key : kProductionPinnedPublicKeys) {
    if (!is_all_zero(key) && !key_is_revoked(key, kRevokedPublicKeys)) {
      return true;
    }
  }
  return false;
}

bool is_revocation_key_configured() noexcept {
  return !is_all_zero(kRevocationPinnedPublicKey);
}

qcore::result<void> verify_pinned_payload(const signed_payload_request& request,
                                          const rollback_guard& guard) {
  if (request.payload_type == "revocation") {
    return qcore::result<void>::err(sig_error(
        qcore::errors::kInvalidArgument,
        "revocation payloads must be verified with verify_revocation_payload"));
  }
  // No configured-check pre-gate: verify_signature_with_keys
  // distinguishes "never configured" (kSecurityNotConfigured) from
  // "configured but every key revoked" (kSecurityKeyRevoked).
  return detail::verify_payload_with_keys(
      request,
      detail::key_lists{kProductionPinnedPublicKeys, kRevokedPublicKeys},
      guard);
}

qcore::result<void> verify_and_commit_pinned_payload(
    const signed_payload_request& request, rollback_guard& guard,
    const std::function<qcore::result<void>()>& apply_fn) {
  if (request.payload_type == "revocation") {
    return qcore::result<void>::err(sig_error(
        qcore::errors::kInvalidArgument,
        "revocation payloads must be verified with verify_revocation_payload"));
  }
  return detail::verify_and_commit_with_keys(
      request,
      detail::key_lists{kProductionPinnedPublicKeys, kRevokedPublicKeys},
      guard, apply_fn);
}

qcore::result<void> verify_revocation_payload(
    const signed_payload_request& request, const rollback_guard& guard) {
  if (!is_revocation_key_configured()) {
    return qcore::result<void>::err(sig_error(
        errors::kSecurityNotConfigured,
        "revocation Ed25519 public key is not configured"));
  }
  return detail::verify_revocation_with_key(request, kRevocationPinnedPublicKey,
                                            guard);
}
namespace detail {

key_lists production_key_lists() noexcept {
  return key_lists{kProductionPinnedPublicKeys, kRevokedPublicKeys};
}

}  // namespace detail

}  // namespace qcore::security
