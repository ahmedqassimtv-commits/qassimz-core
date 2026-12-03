// Portable D2 Authenticode revocation policy and in-memory timestamp store
// (Phase 05 PR 2).
#include "qcore/security/authenticode.hpp"

#include <string>

#include "qcore/error.hpp"
#include "qcore/logging.hpp"
#include "qcore/security/errors.hpp"

namespace qcore::security {

in_memory_revocation_store::in_memory_revocation_store(
    std::optional<std::int64_t> initial_utc) noexcept
    : last_success_utc_(initial_utc) {}

qcore::result<std::optional<std::int64_t>>
in_memory_revocation_store::last_successful_revocation_check_utc() const {
  return qcore::result<std::optional<std::int64_t>>::ok(last_success_utc_);
}

qcore::result<void>
in_memory_revocation_store::record_successful_revocation_check_utc(
    std::int64_t unix_seconds) {
  if (unix_seconds <= 0) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "revocation check timestamp must be positive", "qcore.security"));
  }
  last_success_utc_ = unix_seconds;
  return qcore::result<void>::ok();
}

qcore::result<void> evaluate_revocation_policy(
    const revocation_policy_input& input) {
  if (input.max_offline_age_seconds < 0) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "max_offline_age_seconds must be >= 0", "qcore.security"));
  }

  switch (input.outcome) {
    case revocation_check_outcome::verified_not_revoked:
      return qcore::result<void>::ok();
    case revocation_check_outcome::revoked:
      return qcore::result<void>::err(qcore::make_error(
          errors::kSecurityAuthenticodeInvalid,
          "Authenticode signer certificate is revoked", "qcore.security"));
    case revocation_check_outcome::offline_unavailable:
      break;
  }

  // Decision D2: pinned + cryptographically valid cert accepted offline ONLY
  // within max_offline_age_seconds (default 30 days) of the last verified
  // revocation check; otherwise fail closed.
  if (!input.last_success_utc_seconds.has_value()) {
    return qcore::result<void>::err(qcore::make_error(
        errors::kSecurityRevocationStale,
        "revocation check offline and no prior verified check recorded "
        "(fail-closed)",
        "qcore.security"));
  }

  const std::int64_t last_ok = input.last_success_utc_seconds.value();
  if (input.now_utc_seconds < last_ok) {
    return qcore::result<void>::err(qcore::make_error(
        errors::kSecurityRevocationStale,
        "system clock precedes last revocation check timestamp (fail-closed)",
        "qcore.security"));
  }

  const std::int64_t age = input.now_utc_seconds - last_ok;
  if (age > input.max_offline_age_seconds) {
    return qcore::result<void>::err(qcore::make_error(
        errors::kSecurityRevocationStale,
        "offline revocation grace window exceeded (age=" + std::to_string(age) +
            "s)",
        "qcore.security"));
  }

  qcore::logging::logger::instance().warning(
      "Authenticode revocation check offline; accepting pinned certificate "
      "within grace window",
      "qcore.security", {{"age_seconds", std::to_string(age)}});
  return qcore::result<void>::ok();
}

}  // namespace qcore::security
