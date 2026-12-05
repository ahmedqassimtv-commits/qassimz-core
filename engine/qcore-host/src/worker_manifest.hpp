// qcore::host::detail::verify_worker_manifest — signed worker
// manifest verification (Phase 06 Step 3).
//
// Before the supervisor launches qassimz-ipc-worker, the worker
// executable must be described by a signed manifest sitting next
// to it:
//
//   worker-manifest.json   {"version": <int>, "sha256": "<hex>"}
//   worker-manifest.sig    raw 64-byte Ed25519 signature over the
//                          manifest bytes, domain-separated as
//                          payload type "worker-manifest" with the
//                          manifest version (qcore::security
//                          signed transcript)
//
// The manifest is machine-generated at packaging time, so the
// shape check is strict: a JSON object with exactly the keys
// "version" and "sha256", version an integer >= 1 within exact
// JSON double range, sha256 exactly 64 hex characters. Anything
// else is malformed and rejected.
//
// Verification order: parse -> SHA-256(exe bytes) compared
// (constant-time) against the manifest digest -> signature +
// rollback verification through the injected verifier. The hash
// comparison runs BEFORE verify-and-commit on purpose: a manifest
// whose hash does not describe this executable must not consume
// its version number in the rollback guard. The order cannot
// weaken anything — the hash field is only trusted after the
// signature verifies, and a forged manifest with a matching hash
// still fails the signature check.
//
// Launch semantics vs update semantics: verify_and_commit_*
// delegates monotonicity to rollback_guard::record_seen(), whose
// contract (version strictly greater) fits payload *application*
// (an update must never apply twice). Launch verification is
// different: re-verifying the same installed worker version on
// every host start is the normal case, not a rollback.
// launch_rollback_guard adapts the persistent guard to launch
// semantics — a version equal to the highest committed one is
// accepted (the signature is still verified on every launch,
// before record_seen is reached), a lower version is rejected
// as a rollback, and a higher version commits through the inner
// guard's atomic persist. The persistent guard itself is
// untouched.
//
// Portable header (no Win32): unit-tested on Linux and Windows.
#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>

#include "qcore/error.hpp"
#include "qcore/json/json.hpp"
#include "qcore/result.hpp"
#include "qcore/security/crypto.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/signature.hpp"

namespace qcore::host::detail {

// Payload type bound into the signed transcript for worker
// manifests; also the rollback-guard key.
inline constexpr std::string_view kWorkerManifestPayloadType =
    "worker-manifest";

// Verifies one signed payload request (signature + rollback +
// commit). Production: verify_and_commit_pinned_payload over a
// launch_rollback_guard. Tests: the test-key seam.
using manifest_verifier_fn = std::function<qcore::result<void>(
    const qcore::security::signed_payload_request&)>;

// Launch-semantics adapter over a rollback guard (see header
// note). Non-owning; the inner guard must outlive the adapter.
class launch_rollback_guard final : public qcore::security::rollback_guard {
 public:
  explicit launch_rollback_guard(
      qcore::security::rollback_guard& inner) noexcept
      : inner_(inner) {}

  qcore::result<std::uint64_t> highest_seen(
      std::string_view payload_type) const override {
    return inner_.highest_seen(payload_type);
  }

  qcore::result<void> record_seen(std::string_view payload_type,
                                  std::uint64_t version) override {
    const qcore::result<std::uint64_t> seen =
        inner_.highest_seen(payload_type);
    if (!seen.has_value()) {
      return qcore::result<void>::err(seen.error());
    }
    if (version < seen.value()) {
      return qcore::result<void>::err(qcore::make_error(
          qcore::security::errors::kSecurityRollbackRejected,
          "worker manifest version is older than the highest "
          "version already launched",
          "qcore.security"));
    }
    if (version == seen.value()) {
      // The same installed version, re-verified at this launch.
      // The signature was verified before record_seen was
      // reached; nothing new to persist.
      return qcore::result<void>::ok();
    }
    qcore::result<void> recorded =
        inner_.record_seen(payload_type, version);
    if (!recorded.has_value() &&
        recorded.error().code ==
            qcore::security::errors::kSecurityRollbackRejected) {
      // A concurrent commit of this same version won the race
      // between the read above and the inner commit; that is the
      // equal-version case, not a rollback.
      const qcore::result<std::uint64_t> now =
          inner_.highest_seen(payload_type);
      if (now.has_value() && now.value() == version) {
        return qcore::result<void>::ok();
      }
    }
    return recorded;
  }

 private:
  qcore::security::rollback_guard& inner_;
};

namespace manifest_detail {

inline qcore::error manifest_error(int code, const std::string& message) {
  return qcore::make_error(code, message, "qcore.security");
}

inline qcore::error malformed(const std::string& reason) {
  return manifest_error(
      qcore::security::errors::kSecuritySignatureInvalid,
      "worker manifest is malformed: " + reason);
}

inline bool hex_digit_value(char c, std::uint8_t& out) noexcept {
  if (c >= '0' && c <= '9') {
    out = static_cast<std::uint8_t>(c - '0');
    return true;
  }
  if (c >= 'a' && c <= 'f') {
    out = static_cast<std::uint8_t>(c - 'a' + 10);
    return true;
  }
  if (c >= 'A' && c <= 'F') {
    out = static_cast<std::uint8_t>(c - 'A' + 10);
    return true;
  }
  return false;
}

inline qcore::result<qcore::security::sha256_digest> parse_sha256_hex(
    const std::string& text) {
  if (text.size() != qcore::security::kSha256DigestBytes * 2U) {
    return qcore::result<qcore::security::sha256_digest>::err(
        malformed("sha256 must be 64 hex characters"));
  }
  qcore::security::sha256_digest digest{};
  for (std::size_t i = 0; i < digest.size(); ++i) {
    std::uint8_t high = 0;
    std::uint8_t low = 0;
    if (!hex_digit_value(text[2U * i], high) ||
        !hex_digit_value(text[2U * i + 1U], low)) {
      return qcore::result<qcore::security::sha256_digest>::err(
          malformed("sha256 must be 64 hex characters"));
    }
    // Cast before shifting: uint8_t promotes to signed int, and
    // bugprone-signed-bitwise (CI gate) rejects bitwise ops on
    // signed operands.
    const unsigned high_bits = static_cast<unsigned>(high);
    const unsigned low_bits = static_cast<unsigned>(low);
    digest[i] = static_cast<std::uint8_t>((high_bits << 4U) | low_bits);
  }
  return qcore::result<qcore::security::sha256_digest>::ok(digest);
}

struct parsed_manifest {
  std::uint64_t version = 0;
  qcore::security::sha256_digest sha256{};
};

inline qcore::result<parsed_manifest> parse_manifest(
    std::span<const std::uint8_t> manifest_bytes) {
  const std::string text(
      reinterpret_cast<const char*>(manifest_bytes.data()),
      manifest_bytes.size());
  const qcore::result<qcore::json::value> parsed =
      qcore::json::parse(text);
  if (!parsed.has_value()) {
    return qcore::result<parsed_manifest>::err(
        malformed(parsed.error().message));
  }
  const qcore::json::value& root = parsed.value();
  if (!root.is_object()) {
    return qcore::result<parsed_manifest>::err(
        malformed("root must be a JSON object"));
  }
  const qcore::json::value::object_type& object = root.as_object();
  if (object.size() != 2U) {
    return qcore::result<parsed_manifest>::err(malformed(
        "exactly the keys \"version\" and \"sha256\" are allowed"));
  }
  const qcore::json::value* version_value = root.find("version");
  const qcore::json::value* sha_value = root.find("sha256");
  if (version_value == nullptr || sha_value == nullptr) {
    return qcore::result<parsed_manifest>::err(malformed(
        "exactly the keys \"version\" and \"sha256\" are allowed"));
  }
  if (!version_value->is_number()) {
    return qcore::result<parsed_manifest>::err(
        malformed("version must be an integer"));
  }
  const double version_number = version_value->as_number();
  // JSON numbers are doubles here: only integers up to 2^53 - 1
  // round-trip exactly, and the rollback guard caps counters
  // there too.
  constexpr double kMaxExactVersion = 9007199254740991.0;  // 2^53 - 1
  if (!(version_number >= 1.0) || version_number > kMaxExactVersion ||
      std::floor(version_number) != version_number) {
    return qcore::result<parsed_manifest>::err(
        malformed("version must be an integer >= 1"));
  }
  if (!sha_value->is_string()) {
    return qcore::result<parsed_manifest>::err(
        malformed("sha256 must be a string"));
  }
  const qcore::result<qcore::security::sha256_digest> digest =
      parse_sha256_hex(sha_value->as_string());
  if (!digest.has_value()) {
    return qcore::result<parsed_manifest>::err(digest.error());
  }
  parsed_manifest out;
  out.version = static_cast<std::uint64_t>(version_number);
  out.sha256 = digest.value();
  return qcore::result<parsed_manifest>::ok(out);
}

}  // namespace manifest_detail

// The three byte inputs to manifest verification, bundled so
// the same-typed spans cannot be swapped at a call site
// (Zero-Surprise rule).
struct worker_manifest_inputs {
  std::span<const std::uint8_t> manifest_bytes;
  std::span<const std::uint8_t> signature_bytes;
  std::span<const std::uint8_t> exe_bytes;
};

// Verifies a worker manifest + signature against the worker
// executable bytes. Fails closed on every defect: malformed
// manifest, wrong signature size, hash mismatch, signature or
// rollback rejection from the verifier. The verifier receives
// the request with payload_type "worker-manifest", the raw
// manifest bytes as payload, and the manifest version.
inline qcore::result<void> verify_worker_manifest(
    const worker_manifest_inputs& inputs,
    const manifest_verifier_fn& verifier) {
  const std::span<const std::uint8_t> manifest_bytes =
      inputs.manifest_bytes;
  const std::span<const std::uint8_t> signature_bytes =
      inputs.signature_bytes;
  const std::span<const std::uint8_t> exe_bytes = inputs.exe_bytes;
  if (!verifier) {
    return qcore::result<void>::err(manifest_detail::manifest_error(
        qcore::errors::kInvalidArgument,
        "worker manifest verifier must not be empty"));
  }
  if (signature_bytes.size() !=
      qcore::security::kEd25519SignatureBytes) {
    return qcore::result<void>::err(manifest_detail::manifest_error(
        qcore::security::errors::kSecuritySignatureInvalid,
        "worker manifest signature must be 64 bytes"));
  }
  const qcore::result<manifest_detail::parsed_manifest> manifest =
      manifest_detail::parse_manifest(manifest_bytes);
  if (!manifest.has_value()) {
    return qcore::result<void>::err(manifest.error());
  }
  const qcore::result<qcore::security::sha256_digest> exe_digest =
      qcore::security::sha256(exe_bytes);
  if (!exe_digest.has_value()) {
    return qcore::result<void>::err(exe_digest.error());
  }
  if (!qcore::security::constant_time_equal(
          std::span<const std::uint8_t>(exe_digest.value()),
          std::span<const std::uint8_t>(manifest.value().sha256))) {
    return qcore::result<void>::err(manifest_detail::manifest_error(
        qcore::security::errors::kSecuritySignatureInvalid,
        "worker manifest sha256 does not match the worker "
        "executable"));
  }
  const qcore::security::signed_payload_request request{
      kWorkerManifestPayloadType, manifest_bytes, signature_bytes,
      manifest.value().version};
  return verifier(request);
}

}  // namespace qcore::host::detail
