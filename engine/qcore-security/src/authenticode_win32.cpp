// Windows Authenticode verification via WinVerifyTrust on an open file handle
// (Phase 05 PR 2, no TOCTOU, publisher thumbprint pinning, D2 revocation).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/security/authenticode.hpp"
#include "qcore/security/crypto.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/process_hardening.hpp"

namespace qcore::security {
namespace {

bool is_all_zero_digest(const sha256_digest& digest) noexcept {
  std::uint8_t acc = 0;
  for (const std::uint8_t byte : digest) {
    acc |= byte;
  }
  return acc == 0U;
}

std::int64_t resolve_now_utc(std::int64_t override_utc) noexcept {
  if (override_utc > 0) {
    return override_utc;
  }
  const auto now = std::chrono::system_clock::now();
  return std::chrono::duration_cast<std::chrono::seconds>(
             now.time_since_epoch())
      .count();
}

bool is_revocation_offline_status(LONG status) noexcept {
  return status == CERT_E_REVOCATION_FAILURE ||
         status == CRYPT_E_NO_REVOCATION_CHECK ||
         status == CRYPT_E_REVOCATION_OFFLINE;
}

qcore::error auth_error(int code, const std::string& message) {
  return qcore::make_error(code, message, "qcore.security");
}

qcore::error auth_status_error(int code, const std::string& what, LONG status) {
  return auth_error(
      code, what + " (status=" + std::to_string(static_cast<long>(status)) +
                ")");
}

struct wintrust_state_guard {
  GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
  WINTRUST_FILE_INFO file_info{};
  WINTRUST_DATA data{};
  bool needs_close = false;

  wintrust_state_guard() noexcept = default;
  ~wintrust_state_guard() noexcept {
    if (needs_close) {
      data.dwStateAction = WTD_STATEACTION_CLOSE;
      static_cast<void>(::WinVerifyTrust(nullptr, &action, &data));
      needs_close = false;
    }
  }
  wintrust_state_guard(const wintrust_state_guard&) = delete;
  wintrust_state_guard& operator=(const wintrust_state_guard&) = delete;
  wintrust_state_guard(wintrust_state_guard&&) = delete;
  wintrust_state_guard& operator=(wintrust_state_guard&&) = delete;
};

qcore::result<sha256_digest> extract_leaf_thumbprint_from_state(
    HANDLE state_data) {
  if (state_data == nullptr) {
    return qcore::result<sha256_digest>::err(auth_error(
        errors::kSecurityAuthenticodeInvalid, "WinVerifyTrust state is null"));
  }
  CRYPT_PROVIDER_DATA* prov_data =
      ::WTHelperProvDataFromStateData(state_data);
  if (prov_data == nullptr) {
    return qcore::result<sha256_digest>::err(auth_error(
        errors::kSecurityAuthenticodeInvalid,
        "WTHelperProvDataFromStateData returned null"));
  }
  CRYPT_PROVIDER_SGNR* signer =
      ::WTHelperGetProvSignerFromChain(prov_data, 0, FALSE, 0);
  if (signer == nullptr) {
    return qcore::result<sha256_digest>::err(auth_error(
        errors::kSecurityAuthenticodeInvalid,
        "no Authenticode signer found in certificate chain"));
  }
  CRYPT_PROVIDER_CERT* cert = ::WTHelperGetProvCertFromChain(signer, 0);
  if (cert == nullptr || cert->pCert == nullptr ||
      cert->pCert->pbCertEncoded == nullptr ||
      cert->pCert->cbCertEncoded == 0) {
    return qcore::result<sha256_digest>::err(auth_error(
        errors::kSecurityAuthenticodeInvalid,
        "signer leaf certificate missing or empty"));
  }
  const std::span<const std::uint8_t> der(
      cert->pCert->pbCertEncoded,
      static_cast<std::size_t>(cert->pCert->cbCertEncoded));
  return sha256(der);
}

LONG run_win_verify_trust(const std::wstring& canonical_path, HANDLE raw_handle,
                          bool check_revocation, wintrust_state_guard& guard) {
  guard.file_info = {};
  guard.file_info.cbStruct = sizeof(WINTRUST_FILE_INFO);
  guard.file_info.pcwszFilePath = canonical_path.c_str();
  guard.file_info.hFile = raw_handle;
  guard.file_info.pgKnownSubject = nullptr;

  guard.data = {};
  guard.data.cbStruct = sizeof(WINTRUST_DATA);
  guard.data.dwUIChoice = WTD_UI_NONE;
  guard.data.fdwRevocationChecks =
      check_revocation ? WTD_REVOKE_WHOLECHAIN : WTD_REVOKE_NONE;
  guard.data.dwUnionChoice = WTD_CHOICE_FILE;
  guard.data.pFile = &guard.file_info;
  guard.data.dwStateAction = WTD_STATEACTION_VERIFY;
  guard.data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;
  if (check_revocation) {
    guard.data.dwProvFlags |= WTD_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT;
  }

  guard.needs_close = true;
  return ::WinVerifyTrust(nullptr, &guard.action, &guard.data);
}

}  // namespace

qcore::result<void> verify_authenticode_handle(
    const unique_file_handle& handle,
    const authenticode_verify_options& options) {
  if (!handle) {
    return qcore::result<void>::err(auth_error(
        qcore::errors::kInvalidArgument, "file handle must not be empty"));
  }
  if (is_all_zero_digest(options.pinned_sha256_thumbprint)) {
    return qcore::result<void>::err(auth_error(
        qcore::errors::kInvalidArgument,
        "pinned_sha256_thumbprint must be non-zero"));
  }
  if (options.max_offline_age_seconds < 0) {
    return qcore::result<void>::err(auth_error(
        qcore::errors::kInvalidArgument,
        "max_offline_age_seconds must be >= 0"));
  }

  auto canonical_res = final_path_of_handle(handle);
  if (!canonical_res.has_value()) {
    return qcore::result<void>::err(canonical_res.error());
  }
  const std::wstring canonical_wide =
      std::move(canonical_res).take_value().native();
  const std::int64_t now_utc = resolve_now_utc(options.now_utc_seconds);

  // Primary check: full signature + trust chain + cache-only revocation.
  wintrust_state_guard primary_guard;
  const LONG primary_status = run_win_verify_trust(
      canonical_wide, handle.native_handle(), true, primary_guard);

  if (primary_status == ERROR_SUCCESS) {
    auto thumb_res =
        extract_leaf_thumbprint_from_state(primary_guard.data.hWVTStateData);
    if (!thumb_res.has_value()) {
      return qcore::result<void>::err(thumb_res.error());
    }
    if (!constant_time_equal(thumb_res.value(),
                             options.pinned_sha256_thumbprint)) {
      return qcore::result<void>::err(auth_error(
          errors::kSecurityThumbprintMismatch,
          "Authenticode signer certificate thumbprint does not match pin"));
    }
    if (options.revocation_store != nullptr) {
      auto recorded =
          options.revocation_store->record_successful_revocation_check_utc(
              now_utc);
      if (!recorded.has_value()) {
        return recorded;
      }
    }
    return qcore::result<void>::ok();
  }

  if (primary_status == CERT_E_REVOKED) {
    return qcore::result<void>::err(auth_status_error(
        errors::kSecurityAuthenticodeInvalid,
        "Authenticode certificate is revoked", primary_status));
  }

  if (!is_revocation_offline_status(primary_status)) {
    return qcore::result<void>::err(auth_status_error(
        errors::kSecurityAuthenticodeInvalid, "WinVerifyTrust failed",
        primary_status));
  }

  // Revocation data was unavailable in cache. Before consulting the 30-day
  // offline grace policy, verify that the cryptographic signature, chain trust,
  // and pinned signer thumbprint are ALL strictly valid.
  wintrust_state_guard chain_guard;
  const LONG chain_status = run_win_verify_trust(
      canonical_wide, handle.native_handle(), false, chain_guard);
  if (chain_status != ERROR_SUCCESS) {
    return qcore::result<void>::err(auth_status_error(
        errors::kSecurityAuthenticodeInvalid,
        "WinVerifyTrust signature/chain verification failed", chain_status));
  }

  auto thumb_res =
      extract_leaf_thumbprint_from_state(chain_guard.data.hWVTStateData);
  if (!thumb_res.has_value()) {
    return qcore::result<void>::err(thumb_res.error());
  }
  if (!constant_time_equal(thumb_res.value(),
                           options.pinned_sha256_thumbprint)) {
    return qcore::result<void>::err(auth_error(
        errors::kSecurityThumbprintMismatch,
        "Authenticode signer certificate thumbprint does not match pin"));
  }

  std::optional<std::int64_t> last_success;
  if (options.revocation_store != nullptr) {
    auto last_res =
        options.revocation_store->last_successful_revocation_check_utc();
    if (!last_res.has_value()) {
      return qcore::result<void>::err(last_res.error());
    }
    last_success = last_res.value();
  }

  return evaluate_revocation_policy(revocation_policy_input{
      revocation_check_outcome::offline_unavailable,
      now_utc,
      last_success,
      options.max_offline_age_seconds,
  });
}

qcore::result<void> verify_authenticode_file(
    const std::filesystem::path& path,
    const authenticode_verify_options& options) {
  auto opened = open_file_no_reparse(
      path, open_file_options{file_access::read, file_share::read});
  if (!opened.has_value()) {
    return qcore::result<void>::err(opened.error());
  }
  const unique_file_handle handle = std::move(opened).take_value();
  return verify_authenticode_handle(handle, options);
}

qcore::result<sha256_digest> extract_signer_sha256_thumbprint(
    const std::filesystem::path& path) {
  auto opened = open_file_no_reparse(
      path, open_file_options{file_access::read, file_share::read});
  if (!opened.has_value()) {
    return qcore::result<sha256_digest>::err(opened.error());
  }
  const unique_file_handle handle = std::move(opened).take_value();
  auto canonical_res = final_path_of_handle(handle);
  if (!canonical_res.has_value()) {
    return qcore::result<sha256_digest>::err(canonical_res.error());
  }
  const std::wstring canonical_wide =
      std::move(canonical_res).take_value().native();

  wintrust_state_guard guard;
  const LONG status = run_win_verify_trust(
      canonical_wide, handle.native_handle(), false, guard);
  if (status != ERROR_SUCCESS) {
    return qcore::result<sha256_digest>::err(auth_status_error(
        errors::kSecurityAuthenticodeInvalid,
        "WinVerifyTrust failed while extracting signer thumbprint", status));
  }
  return extract_leaf_thumbprint_from_state(guard.data.hWVTStateData);
}

}  // namespace qcore::security
