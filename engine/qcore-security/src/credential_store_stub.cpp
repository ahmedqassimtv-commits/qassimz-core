// Non-Windows stub for Windows Credential Manager (Phase 05 PR 2).
#include "qcore/security/credential_store.hpp"

#include "qcore/error.hpp"

namespace qcore::security {

qcore::result<void> credential_store(std::string_view purpose,
                                     const secret_buffer& secret) {
  const auto target = build_credential_target_name(purpose);
  if (!target.has_value()) {
    return qcore::result<void>::err(target.error());
  }
  if (secret.size() > kMaxCredentialSecretBytes) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "credential secret exceeds 512-byte generic credential limit",
        "qcore.security"));
  }
  return qcore::result<void>::err(qcore::make_error(
      qcore::errors::kUnsupported,
      "Windows Credential Manager is only supported on Windows",
      "qcore.security"));
}

qcore::result<secret_buffer> credential_load(std::string_view purpose) {
  const auto target = build_credential_target_name(purpose);
  if (!target.has_value()) {
    return qcore::result<secret_buffer>::err(target.error());
  }
  return qcore::result<secret_buffer>::err(qcore::make_error(
      qcore::errors::kUnsupported,
      "Windows Credential Manager is only supported on Windows",
      "qcore.security"));
}

qcore::result<void> credential_erase(std::string_view purpose) {
  const auto target = build_credential_target_name(purpose);
  if (!target.has_value()) {
    return qcore::result<void>::err(target.error());
  }
  return qcore::result<void>::err(qcore::make_error(
      qcore::errors::kUnsupported,
      "Windows Credential Manager is only supported on Windows",
      "qcore.security"));
}

}  // namespace qcore::security
