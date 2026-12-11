// qcore::security::authenticode — Authenticode binary verification via
// WinVerifyTrust on an open file handle (no TOCTOU), publisher SHA-256
// thumbprint pinning, and bounded 30-day offline revocation policy
// (Phase 05 PR 2, decision D2).
//
// Pure C++20 public header: no <windows.h>, no <wintrust.h>, no <wincrypt.h>.
#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>

#include "qcore/result.hpp"
#include "qcore/security/crypto.hpp"
#include "qcore/security/dpapi.hpp"
#include "qcore/security/revocation_state.hpp"
#include "qcore/security/process_hardening.hpp"

namespace qcore::security {

// Decision D2: pinned + cryptographically valid certificates are accepted
// offline up to 30 days after the last successful revocation check, then
// fail closed with kSecurityRevocationStale. The cap itself is defined once,
// in revocation_state.hpp, as kRevocationOfflineMaxAgeSeconds.

// Stores the UTC Unix timestamp of the last successful online/cached
// revocation check (in-memory in PR 2; DPAPI-protected persistent store in
// PR 4).
class revocation_timestamp_store {
 public:
  revocation_timestamp_store() = default;
  revocation_timestamp_store(const revocation_timestamp_store&) = delete;
  revocation_timestamp_store& operator=(const revocation_timestamp_store&) =
      delete;
  revocation_timestamp_store(revocation_timestamp_store&&) = delete;
  revocation_timestamp_store& operator=(revocation_timestamp_store&&) = delete;
  virtual ~revocation_timestamp_store() = default;

  virtual qcore::result<std::optional<std::int64_t>>
  last_successful_revocation_check_utc() const = 0;

  virtual qcore::result<void> record_successful_revocation_check_utc(
      std::int64_t unix_seconds) = 0;
};

class in_memory_revocation_store final : public revocation_timestamp_store {
 public:
  explicit in_memory_revocation_store(
      std::optional<std::int64_t> initial_utc = std::nullopt) noexcept;

  qcore::result<std::optional<std::int64_t>>
  last_successful_revocation_check_utc() const override;

  qcore::result<void> record_successful_revocation_check_utc(
      std::int64_t unix_seconds) override;

 private:
  std::optional<std::int64_t> last_success_utc_;
};

// The revoked-key set as data needs a store family of its own, but only one
// store *interface* per module: this one sits beside the timestamp store and
// is the only way a revocation_state is persisted.
class revocation_state_store {
public:
    revocation_state_store() = default;
    revocation_state_store(const revocation_state_store&) = delete;
    revocation_state_store& operator=(const revocation_state_store&) = delete;
    revocation_state_store(revocation_state_store&&) = delete;
    revocation_state_store& operator=(revocation_state_store&&) = delete;
    virtual ~revocation_state_store() = default;

    virtual qcore::result<revocation_state> load() const = 0;
    virtual qcore::result<void> save(const revocation_state& state) = 0;
};

class in_memory_revocation_state_store final : public revocation_state_store {
public:
    qcore::result<revocation_state> load() const override;
    qcore::result<void> save(const revocation_state& state) override;

private:
    mutable std::mutex mutex_;
    revocation_state state_;
};

class dpapi_file_revocation_state_store final : public revocation_state_store {
public:
    explicit dpapi_file_revocation_state_store(
        std::filesystem::path file_path,
        std::uint8_t entropy_id = kDpapiDefaultEntropyId);

    qcore::result<revocation_state> load() const override;
    qcore::result<void> save(const revocation_state& state) override;

private:
    mutable std::mutex mutex_;
    std::filesystem::path file_path_;
    std::uint8_t entropy_id_;
};

enum class revocation_check_outcome : std::uint8_t {
  verified_not_revoked = 0,
  revoked = 1,
  offline_unavailable = 2,
};

struct revocation_policy_input {
  revocation_check_outcome outcome =
      revocation_check_outcome::offline_unavailable;
  std::int64_t now_utc_seconds = 0;
  std::optional<std::int64_t> last_success_utc_seconds;
  std::int64_t max_offline_age_seconds = kRevocationOfflineMaxAgeSeconds;
};

// Pure portable D2 revocation policy evaluator (unit-tested on Linux & Windows).
// Accepts verified_not_revoked; rejects revoked (kSecurityAuthenticodeInvalid);
// for offline_unavailable, accepts with a logged warning iff
// last_success_utc_seconds is present, positive, and
// 0 <= (now - last_success) <= max_age — a missing (nullopt) or
// non-positive recorded timestamp, and a clock rollback (now < last_success),
// all fail closed with kSecurityRevocationStale (SEC-10).
qcore::result<void> evaluate_revocation_policy(
    const revocation_policy_input& input);

struct authenticode_verify_options {
  // Required: SHA-256 digest of the expected signer leaf certificate DER bytes.
  // An all-zero thumbprint is rejected fail-closed with kInvalidArgument.
  sha256_digest pinned_sha256_thumbprint{};
  // Optional store for tracking the last verified revocation timestamp. If null
  // and revocation is offline, evaluate_revocation_policy fails closed.
  revocation_timestamp_store* revocation_store = nullptr;
  // Override for current UTC Unix time in seconds; 0 uses system_clock::now().
  std::int64_t now_utc_seconds = 0;
  std::int64_t max_offline_age_seconds = kRevocationOfflineMaxAgeSeconds;
};

// Revocation payloads: verified against the revocation key alone, then
// applied to a revocation_state_store.
qcore::result<void> ingest_revocation_payload(
    const signed_payload_request& request, rollback_guard& guard,
    revocation_state_store& store, std::int64_t now_utc);

qcore::result<void> verify_pinned_payload_with_revocation(
    const signed_payload_request& request, const rollback_guard& guard,
    const revocation_state_store& store, std::int64_t now_utc);

qcore::result<void> verify_and_commit_pinned_payload_with_revocation(
    const signed_payload_request& request, rollback_guard& guard,
    const revocation_state_store& store, std::int64_t now_utc,
    const std::function<qcore::result<void>()>& apply_fn);

// Opens `path` via open_file_no_reparse() (rejecting symlinks/junctions) and
// verifies the Authenticode signature + pinned signer leaf thumbprint directly
// on the open handle (no TOCTOU).
qcore::result<void> verify_authenticode_file(
    const std::filesystem::path& path,
    const authenticode_verify_options& options);

// Verifies an already-open file handle via WinVerifyTrust (WINTRUST_FILE_INFO
// hFile set) + D2 revocation policy. SEC-10: EVERY Authenticode signer in
// the file (nested signatures included) must be error-free across its whole
// certificate chain and its leaf thumbprint must match the pin
// (constant-time); countersigners (timestamp authorities) must be
// error-free but are not pin-matched. Recording the revocation-check
// timestamp after a successful verification is best-effort bookkeeping: a
// store failure is logged and never invalidates the verification result.
qcore::result<void> verify_authenticode_handle(
    const unique_file_handle& handle,
    const authenticode_verify_options& options);

// Extracts the SHA-256 thumbprint of the verified Authenticode signer leaf
// certificate for `path` (reparse-safe; verifies signature & trust chain).
// With multiple signers this returns signer 0's leaf; verify_* enforces
// that every signer's leaf matches the pin (SEC-10).
qcore::result<sha256_digest> extract_signer_sha256_thumbprint(
    const std::filesystem::path& path);

}  // namespace qcore::security
