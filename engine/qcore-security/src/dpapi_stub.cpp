// Non-Windows stub for DPAPI CurrentUser (Phase 05 PR 2).
// Validates envelope headers and entropy_id first so corrupt envelopes still
// fail with kSecurityEnvelopeInvalid on headless Linux test runs.
#include "qcore/security/dpapi.hpp"

#include "dpapi_internal.hpp"
#include "qcore/error.hpp"
#include "qcore/security/errors.hpp"

namespace qcore::security {

qcore::result<std::vector<std::uint8_t>> dpapi_protect(
    std::span<const std::uint8_t> /*plaintext*/, std::uint8_t entropy_id) {
  if (detail::dpapi_entropy_for_id(entropy_id).empty()) {
    return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
        errors::kSecurityEnvelopeInvalid, "unknown DPAPI entropy_id",
        "qcore.security"));
  }
  return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
      qcore::errors::kUnsupported, "DPAPI is only supported on Windows",
      "qcore.security"));
}

qcore::result<secret_buffer> dpapi_unprotect(
    std::span<const std::uint8_t> envelope) {
  const auto parsed = parse_dpapi_envelope(envelope);
  if (!parsed.has_value()) {
    return qcore::result<secret_buffer>::err(parsed.error());
  }
  return qcore::result<secret_buffer>::err(qcore::make_error(
      qcore::errors::kUnsupported, "DPAPI is only supported on Windows",
      "qcore.security"));
}

}  // namespace qcore::security
