// Windows DPAPI CurrentUser implementation (Phase 05 PR 2).
// Standing pin: every OS-allocated DATA_BLOB returned by CryptProtectData or
// CryptUnprotectData is wiped with SecureZeroMemory before LocalFree.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <dpapi.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <vector>

#include "dpapi_internal.hpp"
#include "qcore/error.hpp"
#include "qcore/security/dpapi.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/secret_buffer.hpp"

namespace qcore::security {
namespace {

struct dpapi_blob_guard {
  DATA_BLOB blob{0, nullptr};
  dpapi_blob_guard() noexcept = default;
  ~dpapi_blob_guard() noexcept {
    if (blob.pbData != nullptr) {
      if (blob.cbData > 0) {
        ::SecureZeroMemory(blob.pbData, blob.cbData);
      }
      static_cast<void>(::LocalFree(blob.pbData));
      blob.pbData = nullptr;
      blob.cbData = 0;
    }
  }
  dpapi_blob_guard(const dpapi_blob_guard&) = delete;
  dpapi_blob_guard& operator=(const dpapi_blob_guard&) = delete;
  dpapi_blob_guard(dpapi_blob_guard&&) = delete;
  dpapi_blob_guard& operator=(dpapi_blob_guard&&) = delete;
};

struct zeroing_vector_guard {
  std::vector<std::uint8_t> bytes;
  zeroing_vector_guard() noexcept = default;
  ~zeroing_vector_guard() noexcept {
    if (!bytes.empty()) {
      secure_zero(bytes.data(), bytes.size());
    }
  }
  zeroing_vector_guard(const zeroing_vector_guard&) = delete;
  zeroing_vector_guard& operator=(const zeroing_vector_guard&) = delete;
  zeroing_vector_guard(zeroing_vector_guard&&) = delete;
  zeroing_vector_guard& operator=(zeroing_vector_guard&&) = delete;
};

qcore::error dpapi_win32_error(const std::string& what, DWORD win32_code) {
  return qcore::make_error(
      errors::kSecurityDpapiFailed,
      what + " (win32=" + std::to_string(win32_code) + ")", "qcore.security");
}

}  // namespace

qcore::result<std::vector<std::uint8_t>> dpapi_protect(
    std::span<const std::uint8_t> plaintext, std::uint8_t entropy_id) {
  const std::span<const std::uint8_t> entropy =
      detail::dpapi_entropy_for_id(entropy_id);
  if (entropy.empty()) {
    return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
        errors::kSecurityEnvelopeInvalid, "unknown DPAPI entropy_id",
        "qcore.security"));
  }
  if (plaintext.size() >
      static_cast<std::size_t>(std::numeric_limits<DWORD>::max())) {
    return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "DPAPI plaintext exceeds DWORD length limit", "qcore.security"));
  }

  // Mutable local copies avoid const_cast on DATA_BLOB::pbData and are wiped
  // via RAII before release.
  zeroing_vector_guard plain_copy;
  plain_copy.bytes.assign(plaintext.begin(), plaintext.end());
  zeroing_vector_guard entropy_copy;
  entropy_copy.bytes.assign(entropy.begin(), entropy.end());

  DATA_BLOB in_blob{};
  in_blob.cbData = static_cast<DWORD>(plain_copy.bytes.size());
  // SEC-08: empty plaintext is valid. CryptProtectData rejects a
  // null pbData even for cbData == 0 on some Windows builds, so hand
  // it a valid dummy byte address with a zero length.
  std::uint8_t empty_dummy = 0;
  in_blob.pbData =
      plain_copy.bytes.empty() ? &empty_dummy : plain_copy.bytes.data();

  DATA_BLOB entropy_blob{};
  entropy_blob.cbData = static_cast<DWORD>(entropy_copy.bytes.size());
  entropy_blob.pbData = entropy_copy.bytes.data();

  dpapi_blob_guard out_guard;
  // CurrentUser scope (no CRYPTPROTECT_LOCAL_MACHINE), UI forbidden.
  const BOOL ok = ::CryptProtectData(&in_blob, nullptr, &entropy_blob, nullptr,
                                     nullptr, CRYPTPROTECT_UI_FORBIDDEN,
                                     &out_guard.blob);
  if (ok == FALSE || out_guard.blob.pbData == nullptr ||
      out_guard.blob.cbData == 0) {
    return qcore::result<std::vector<std::uint8_t>>::err(
        dpapi_win32_error("CryptProtectData failed", ::GetLastError()));
  }

  std::vector<std::uint8_t> envelope;
  envelope.reserve(kDpapiEnvelopeHeaderBytes +
                   static_cast<std::size_t>(out_guard.blob.cbData));
  envelope.push_back(static_cast<std::uint8_t>('Q'));
  envelope.push_back(static_cast<std::uint8_t>('S'));
  envelope.push_back(static_cast<std::uint8_t>('E'));
  envelope.push_back(static_cast<std::uint8_t>('C'));
  envelope.push_back(kDpapiEnvelopeVersion);
  envelope.push_back(entropy_id);
  envelope.push_back(0U);
  envelope.push_back(0U);
  envelope.insert(envelope.end(), out_guard.blob.pbData,
                  out_guard.blob.pbData + out_guard.blob.cbData);
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(envelope));
}

qcore::result<secret_buffer> dpapi_unprotect(
    std::span<const std::uint8_t> envelope) {
  const auto parsed = parse_dpapi_envelope(envelope);
  if (!parsed.has_value()) {
    return qcore::result<secret_buffer>::err(parsed.error());
  }
  const dpapi_envelope_view& view = parsed.value();
  if (view.ciphertext.size() >
      static_cast<std::size_t>(std::numeric_limits<DWORD>::max())) {
    return qcore::result<secret_buffer>::err(qcore::make_error(
        errors::kSecurityEnvelopeInvalid,
        "DPAPI ciphertext exceeds DWORD length limit", "qcore.security"));
  }

  const std::span<const std::uint8_t> entropy =
      detail::dpapi_entropy_for_id(view.entropy_id);
  std::vector<std::uint8_t> cipher_copy(view.ciphertext.begin(),
                                        view.ciphertext.end());
  zeroing_vector_guard entropy_copy;
  entropy_copy.bytes.assign(entropy.begin(), entropy.end());

  DATA_BLOB in_blob{};
  in_blob.cbData = static_cast<DWORD>(cipher_copy.size());
  in_blob.pbData = cipher_copy.data();

  DATA_BLOB entropy_blob{};
  entropy_blob.cbData = static_cast<DWORD>(entropy_copy.bytes.size());
  entropy_blob.pbData = entropy_copy.bytes.data();

  dpapi_blob_guard out_guard;
  const BOOL ok = ::CryptUnprotectData(&in_blob, nullptr, &entropy_blob,
                                       nullptr, nullptr,
                                       CRYPTPROTECT_UI_FORBIDDEN,
                                       &out_guard.blob);
  if (ok == FALSE) {
    // SEC-08: distinguish user mismatch / unavailable master key
    // from corruption instead of flattening every failure into one
    // kSecurityDpapiFailed.
    const DWORD win32_code = ::GetLastError();
    switch (detail::classify_dpapi_unprotect_error(win32_code)) {
      case detail::dpapi_unprotect_failure::user_mismatch:
        return qcore::result<secret_buffer>::err(qcore::make_error(
            errors::kSecurityAccessDenied,
            "DPAPI blob belongs to another user (access denied) (win32=" +
                std::to_string(win32_code) + ")",
            "qcore.security"));
      case detail::dpapi_unprotect_failure::key_unavailable:
        return qcore::result<secret_buffer>::err(qcore::make_error(
            errors::kSecurityAccessDenied,
            "DPAPI master key unavailable in this user profile (win32=" +
                std::to_string(win32_code) + ")",
            "qcore.security"));
      case detail::dpapi_unprotect_failure::corrupt_or_tampered:
        return qcore::result<secret_buffer>::err(dpapi_win32_error(
            "CryptUnprotectData failed: envelope data is corrupt or "
            "tampered",
            win32_code));
      case detail::dpapi_unprotect_failure::other:
        return qcore::result<secret_buffer>::err(
            dpapi_win32_error("CryptUnprotectData failed", win32_code));
    }
  }

  const std::span<const std::uint8_t> plain_span =
      (out_guard.blob.pbData != nullptr && out_guard.blob.cbData > 0)
          ? std::span<const std::uint8_t>(
                out_guard.blob.pbData,
                static_cast<std::size_t>(out_guard.blob.cbData))
          : std::span<const std::uint8_t>{};
  // out_guard wipes out_guard.blob with SecureZeroMemory before LocalFree on
  // scope exit.
  return secret_buffer::from_bytes(plain_span);
}

}  // namespace qcore::security
