// Non-Windows stub for WinVerifyTrust Authenticode verification (Phase 05 PR 2).
#include "qcore/security/authenticode.hpp"

#include "qcore/error.hpp"

namespace qcore::security {

qcore::result<void> verify_authenticode_handle(
    const unique_file_handle& /*handle*/,
    const authenticode_verify_options& /*options*/) {
  return qcore::result<void>::err(qcore::make_error(
      qcore::errors::kUnsupported,
      "Authenticode verification is only supported on Windows",
      "qcore.security"));
}

qcore::result<void> verify_authenticode_file(
    const std::filesystem::path& /*path*/,
    const authenticode_verify_options& /*options*/) {
  return qcore::result<void>::err(qcore::make_error(
      qcore::errors::kUnsupported,
      "Authenticode verification is only supported on Windows",
      "qcore.security"));
}

qcore::result<sha256_digest> extract_signer_sha256_thumbprint(
    const std::filesystem::path& /*path*/) {
  return qcore::result<sha256_digest>::err(qcore::make_error(
      qcore::errors::kUnsupported,
      "Authenticode verification is only supported on Windows",
      "qcore.security"));
}

}  // namespace qcore::security
