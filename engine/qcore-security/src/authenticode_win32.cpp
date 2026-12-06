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
#include "authenticode_internal.hpp"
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
  // D-39: 0 is the documented system-clock sentinel; negatives are
  // rejected by the caller before this point, so a non-positive
  // value here means exactly the sentinel — never a silently
  // substituted clock for a malformed override.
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

// SEC-10: checks one signer's certificate chain for errors and
// returns its leaf thumbprint. Every certificate in the chain must
// be error-free — WinVerifyTrust's overall success covers the
// primary signature; nested signers surface their chain state here.
qcore::result<sha256_digest> check_signer_chain(CRYPT_PROVIDER_SGNR* signer,
                                                DWORD signer_index) {
  if (signer == nullptr) {
    return qcore::result<sha256_digest>::err(auth_error(
        errors::kSecurityAuthenticodeInvalid,
        "Authenticode signer missing at index " +
            std::to_string(signer_index)));
  }
  if (signer->dwError != 0) {
    return qcore::result<sha256_digest>::err(auth_status_error(
        errors::kSecurityAuthenticodeInvalid,
        "Authenticode signer " + std::to_string(signer_index) +
            " chain verification failed",
        static_cast<LONG>(signer->dwError)));
  }
  if (signer->csCertChain == 0) {
    return qcore::result<sha256_digest>::err(auth_error(
        errors::kSecurityAuthenticodeInvalid,
        "Authenticode signer " + std::to_string(signer_index) +
            " has an empty certificate chain"));
  }
  sha256_digest leaf_thumbprint{};
  for (DWORD cert_index = 0; cert_index < signer->csCertChain; ++cert_index) {
    CRYPT_PROVIDER_CERT* cert =
        ::WTHelperGetProvCertFromChain(signer, cert_index);
    if (cert == nullptr || cert->pCert == nullptr) {
      return qcore::result<sha256_digest>::err(auth_error(
          errors::kSecurityAuthenticodeInvalid,
          "Authenticode signer " + std::to_string(signer_index) +
              " certificate missing at chain index " +
              std::to_string(cert_index)));
    }
    if (cert->dwError != 0) {
      return qcore::result<sha256_digest>::err(auth_status_error(
          errors::kSecurityAuthenticodeInvalid,
          "Authenticode signer " + std::to_string(signer_index) +
              " certificate chain error at index " +
              std::to_string(cert_index),
          static_cast<LONG>(cert->dwError)));
    }
    if (cert_index == 0) {
      if (cert->pCert->pbCertEncoded == nullptr ||
          cert->pCert->cbCertEncoded == 0) {
        return qcore::result<sha256_digest>::err(auth_error(
            errors::kSecurityAuthenticodeInvalid,
            "signer leaf certificate missing or empty"));
      }
      const std::span<const std::uint8_t> der(
          cert->pCert->pbCertEncoded,
          static_cast<std::size_t>(cert->pCert->cbCertEncoded));
      auto thumb = sha256(der);
      if (!thumb.has_value()) {
        return qcore::result<sha256_digest>::err(thumb.error());
      }
      leaf_thumbprint = thumb.value();
    }
  }
  return qcore::result<sha256_digest>::ok(leaf_thumbprint);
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

namespace detail {

qcore::result<void> verify_signers_against_pin(const void* prov_data_ptr,
                                               const sha256_digest& pin) {
  if (prov_data_ptr == nullptr) {
    return qcore::result<void>::err(auth_error(
        errors::kSecurityAuthenticodeInvalid,
        "WinVerifyTrust provider data is null"));
  }
  auto* prov_data = static_cast<CRYPT_PROVIDER_DATA*>(
      const_cast<void*>(prov_data_ptr));
  if (prov_data->csSigners == 0) {
    return qcore::result<void>::err(auth_error(
        errors::kSecurityAuthenticodeInvalid,
        "no Authenticode signer found in certificate chain"));
  }
  // SEC-10: EVERY signer (nested signatures included) must be
  // error-free and pin-matched. Checking only signer 0 let an
  // appended attacker signature ride along unexamined — appending a
  // nested signature does not invalidate the primary one.
  // D-41: this is a deliberate single-signer constraint — a
  // legitimately dual-signed binary (second signer under a
  // different leaf) is rejected by design, and the error names the
  // constraint so the rejection is not mistaken for tampering.
  // Documented for integrators in docs/PHASE_05_SECURITY_AND_STORAGE.md
  // decision D9 (D-47).
  for (DWORD signer_index = 0; signer_index < prov_data->csSigners;
       ++signer_index) {
    CRYPT_PROVIDER_SGNR* signer = ::WTHelperGetProvSignerFromChain(
        prov_data, signer_index, FALSE, 0);
    auto leaf = check_signer_chain(signer, signer_index);
    if (!leaf.has_value()) {
      return qcore::result<void>::err(leaf.error());
    }
    if (!constant_time_equal(leaf.value(), pin)) {
      return qcore::result<void>::err(auth_error(
          errors::kSecurityThumbprintMismatch,
          "Authenticode signer " + std::to_string(signer_index) +
              " leaf thumbprint does not match pin (single-signer "
              "pin: every signer, nested included, must match the "
              "pinned thumbprint; dual-signed binaries are rejected "
              "by design)"));
    }
    // Countersigners are timestamp authorities: their chains must be
    // error-free, but their leaf is the TSA certificate, never the
    // pinned publisher leaf.
    for (DWORD counter_index = 0; counter_index < signer->csCounterSigners;
         ++counter_index) {
      CRYPT_PROVIDER_SGNR* countersigner = ::WTHelperGetProvSignerFromChain(
          prov_data, signer_index, TRUE, counter_index);
      auto counter_leaf = check_signer_chain(countersigner, signer_index);
      if (!counter_leaf.has_value()) {
        return qcore::result<void>::err(counter_leaf.error());
      }
    }
  }
  return qcore::result<void>::ok();
}

}  // namespace detail

namespace {

// SEC-10: full signer verification from WinVerifyTrust state data.
qcore::result<void> verify_all_signers_from_state(HANDLE state_data,
                                                  const sha256_digest& pin) {
  if (state_data == nullptr) {
    return qcore::result<void>::err(auth_error(
        errors::kSecurityAuthenticodeInvalid, "WinVerifyTrust state is null"));
  }
  CRYPT_PROVIDER_DATA* prov_data =
      ::WTHelperProvDataFromStateData(state_data);
  if (prov_data == nullptr) {
    return qcore::result<void>::err(auth_error(
        errors::kSecurityAuthenticodeInvalid,
        "WTHelperProvDataFromStateData returned null"));
  }
  return detail::verify_signers_against_pin(prov_data, pin);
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
  if (options.now_utc_seconds < 0) {
    // D-39: reject a negative clock override instead of silently
    // substituting the system clock. 0 remains the documented
    // system-clock sentinel, with the same meaning on both paths.
    return qcore::result<void>::err(auth_error(
        qcore::errors::kInvalidArgument,
        "now_utc_seconds must be >= 0 (0 = system clock)"));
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
    auto signers_ok = verify_all_signers_from_state(
        primary_guard.data.hWVTStateData, options.pinned_sha256_thumbprint);
    if (!signers_ok.has_value()) {
      return signers_ok;
    }
    // SEC-10: recording the revocation-check time is bookkeeping; a
    // store failure must not invalidate a successful verification.
    detail::record_revocation_success_best_effort(options.revocation_store,
                                                  now_utc);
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

  auto signers_ok = verify_all_signers_from_state(
      chain_guard.data.hWVTStateData, options.pinned_sha256_thumbprint);
  if (!signers_ok.has_value()) {
    return signers_ok;
  }

  // SEC-10: a store read failure is treated as "no recorded check"
  // so the policy fails closed with kSecurityRevocationStale.
  const std::optional<std::int64_t> last_success =
      detail::read_last_revocation_success_best_effort(
          options.revocation_store);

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
