// Windows Credential Manager implementation (Phase 05 PR 2).
// Standing pin: CredentialBlob returned by CredReadW is wiped with
// SecureZeroMemory before CredFree inside a noexcept RAII guard.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <wincred.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/security/credential_store.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/secret_buffer.hpp"

namespace qcore::security {
namespace {

struct cred_guard {
  PCREDENTIALW cred = nullptr;
  cred_guard() noexcept = default;
  ~cred_guard() noexcept {
    if (cred != nullptr) {
      if (cred->CredentialBlob != nullptr && cred->CredentialBlobSize > 0) {
        ::SecureZeroMemory(cred->CredentialBlob, cred->CredentialBlobSize);
      }
      ::CredFree(cred);
      cred = nullptr;
    }
  }
  cred_guard(const cred_guard&) = delete;
  cred_guard& operator=(const cred_guard&) = delete;
  cred_guard(cred_guard&&) = delete;
  cred_guard& operator=(cred_guard&&) = delete;
};

struct zeroing_bytes_guard {
  std::vector<std::uint8_t> bytes;
  zeroing_bytes_guard() noexcept = default;
  ~zeroing_bytes_guard() noexcept {
    if (!bytes.empty()) {
      secure_zero(bytes.data(), bytes.size());
    }
  }
  zeroing_bytes_guard(const zeroing_bytes_guard&) = delete;
  zeroing_bytes_guard& operator=(const zeroing_bytes_guard&) = delete;
  zeroing_bytes_guard(zeroing_bytes_guard&&) = delete;
  zeroing_bytes_guard& operator=(zeroing_bytes_guard&&) = delete;
};

qcore::result<std::wstring> utf8_to_wide_strict(const std::string& utf8) {
  if (utf8.empty()) {
    return qcore::result<std::wstring>::ok(std::wstring{});
  }
  if (utf8.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    return qcore::result<std::wstring>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "UTF-8 string exceeds int length",
        "qcore.security"));
  }
  const auto in_len = static_cast<int>(utf8.size());
  const int needed = ::MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, utf8.c_str(), in_len, nullptr, 0);
  if (needed <= 0) {
    return qcore::result<std::wstring>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "credential target is not valid UTF-8",
        "qcore.security"));
  }
  std::wstring wide(static_cast<std::size_t>(needed), L'\0');
  const int written = ::MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, utf8.c_str(), in_len, wide.data(), needed);
  if (written != needed) {
    return qcore::result<std::wstring>::err(qcore::make_error(
        errors::kSecurityCredentialFailed, "MultiByteToWideChar failed",
        "qcore.security"));
  }
  return qcore::result<std::wstring>::ok(std::move(wide));
}

qcore::error cred_win32_error(int code, const std::string& what,
                              DWORD win32_code) {
  return qcore::make_error(
      code, what + " (win32=" + std::to_string(win32_code) + ")",
      "qcore.security");
}

}  // namespace

qcore::result<void> credential_store(std::string_view purpose,
                                     const secret_buffer& secret) {
  const auto target_utf8 = build_credential_target_name(purpose);
  if (!target_utf8.has_value()) {
    return qcore::result<void>::err(target_utf8.error());
  }
  if (secret.size() > kMaxCredentialSecretBytes) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "credential secret exceeds 512-byte generic credential limit",
        "qcore.security"));
  }
  auto target_wide_res = utf8_to_wide_strict(target_utf8.value());
  if (!target_wide_res.has_value()) {
    return qcore::result<void>::err(target_wide_res.error());
  }
  std::wstring target_wide = std::move(target_wide_res).take_value();

  zeroing_bytes_guard blob_copy;
  const std::span<const std::uint8_t> secret_bytes = secret.bytes();
  blob_copy.bytes.assign(secret_bytes.begin(), secret_bytes.end());

  CREDENTIALW cred{};
  cred.Type = CRED_TYPE_GENERIC;
  cred.TargetName = target_wide.data();
  cred.CredentialBlobSize = static_cast<DWORD>(blob_copy.bytes.size());
  cred.CredentialBlob =
      blob_copy.bytes.empty() ? nullptr : blob_copy.bytes.data();
  cred.Persist = CRED_PERSIST_LOCAL_MACHINE;

  if (::CredWriteW(&cred, 0) == FALSE) {
    return qcore::result<void>::err(cred_win32_error(
        errors::kSecurityCredentialFailed, "CredWriteW failed",
        ::GetLastError()));
  }
  return qcore::result<void>::ok();
}

qcore::result<secret_buffer> credential_load(std::string_view purpose) {
  const auto target_utf8 = build_credential_target_name(purpose);
  if (!target_utf8.has_value()) {
    return qcore::result<secret_buffer>::err(target_utf8.error());
  }
  auto target_wide_res = utf8_to_wide_strict(target_utf8.value());
  if (!target_wide_res.has_value()) {
    return qcore::result<secret_buffer>::err(target_wide_res.error());
  }
  const std::wstring target_wide = std::move(target_wide_res).take_value();

  cred_guard loaded;
  if (::CredReadW(target_wide.c_str(), CRED_TYPE_GENERIC, 0, &loaded.cred) ==
      FALSE) {
    const DWORD err = ::GetLastError();
    const int code = err == ERROR_NOT_FOUND
                         ? qcore::errors::kNotFound
                         : errors::kSecurityCredentialFailed;
    return qcore::result<secret_buffer>::err(
        cred_win32_error(code, "CredReadW failed", err));
  }

  const std::span<const std::uint8_t> secret_span =
      (loaded.cred != nullptr && loaded.cred->CredentialBlob != nullptr &&
       loaded.cred->CredentialBlobSize > 0)
          ? std::span<const std::uint8_t>(
                loaded.cred->CredentialBlob,
                static_cast<std::size_t>(loaded.cred->CredentialBlobSize))
          : std::span<const std::uint8_t>{};
  // loaded wipes CredentialBlob with SecureZeroMemory before CredFree on exit.
  return secret_buffer::from_bytes(secret_span);
}

qcore::result<void> credential_erase(std::string_view purpose) {
  const auto target_utf8 = build_credential_target_name(purpose);
  if (!target_utf8.has_value()) {
    return qcore::result<void>::err(target_utf8.error());
  }
  auto target_wide_res = utf8_to_wide_strict(target_utf8.value());
  if (!target_wide_res.has_value()) {
    return qcore::result<void>::err(target_wide_res.error());
  }
  const std::wstring target_wide = std::move(target_wide_res).take_value();

  if (::CredDeleteW(target_wide.c_str(), CRED_TYPE_GENERIC, 0) == FALSE) {
    const DWORD err = ::GetLastError();
    const int code = err == ERROR_NOT_FOUND
                         ? qcore::errors::kNotFound
                         : errors::kSecurityCredentialFailed;
    return qcore::result<void>::err(
        cred_win32_error(code, "CredDeleteW failed", err));
  }
  return qcore::result<void>::ok();
}

}  // namespace qcore::security
