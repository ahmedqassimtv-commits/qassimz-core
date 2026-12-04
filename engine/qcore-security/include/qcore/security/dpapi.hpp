// qcore::security::dpapi — versioned DPAPI CurrentUser envelope with
// application entropy (Phase 05 PR 2).
//
// Wire format (8-byte header + DPAPI ciphertext):
//   [0..3]  magic      = "QSEC"
//   [4]     version    = 1 (uint8)
//   [5]     entropy_id = non-zero app entropy selector (uint8; supports rotation)
//   [6..7]  reserved   = 0 (uint16 LE)
//   [8..]   dpapi_blob = non-empty DPAPI CurrentUser ciphertext
//
// Pure C++20 public header: no <windows.h>, no <dpapi.h>.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "qcore/result.hpp"
#include "qcore/security/secret_buffer.hpp"

namespace qcore::security {

inline constexpr std::uint8_t kDpapiEnvelopeVersion = 1;
inline constexpr std::uint8_t kDpapiDefaultEntropyId = 1;
inline constexpr std::size_t kDpapiEnvelopeHeaderBytes = 8;

struct dpapi_envelope_view {
  std::uint8_t version = 0;
  std::uint8_t entropy_id = 0;
  std::span<const std::uint8_t> ciphertext;
};

// Validates and parses an envelope header (portable; tested on Linux and
// Windows). Rejects truncated, bad-magic, unsupported-version, unknown
// entropy_id, or non-zero-reserved inputs with kSecurityEnvelopeInvalid.
qcore::result<dpapi_envelope_view> parse_dpapi_envelope(
    std::span<const std::uint8_t> envelope);

// Protects `plaintext` with Windows DPAPI CurrentUser (CRYPTPROTECT_UI_FORBIDDEN)
// and wraps it in a versioned QSEC envelope bound to `entropy_id`. Empty
// plaintext is valid input: it produces a normal envelope whose unprotect
// returns an empty secret_buffer (SEC-08).
qcore::result<std::vector<std::uint8_t>> dpapi_protect(
    std::span<const std::uint8_t> plaintext,
    std::uint8_t entropy_id = kDpapiDefaultEntropyId);

// Validates `envelope`, decrypts via Windows DPAPI CurrentUser using the
// entropy selected by `entropy_id`, and returns plaintext inside a heap-backed
// secret_buffer. OS plaintext buffers are wiped with SecureZeroMemory before
// LocalFree.
qcore::result<secret_buffer> dpapi_unprotect(
    std::span<const std::uint8_t> envelope);

namespace detail {

// SEC-08: classification of a CryptUnprotectData failure. DPAPI
// CurrentUser blobs cannot distinguish every cause at the API level
// (a wrong-user blob and a tampered blob both surface as
// NTE_BAD_DATA), so the kinds name exactly what the Win32 code
// proves — no more:
//  - user_mismatch: the blob belongs to another user / access denied
//    (ERROR_ACCESS_DENIED) -> kSecurityAccessDenied
//  - key_unavailable: the master key is not available in this
//    profile (NTE_BAD_KEY_STATE / NTE_BAD_KEYSET / CRYPT_E_NOT_FOUND)
//    -> kSecurityAccessDenied with a distinct message
//  - corrupt_or_tampered: ERROR_INVALID_DATA / NTE_BAD_DATA ->
//    kSecurityDpapiFailed
//  - other: anything else -> kSecurityDpapiFailed
enum class dpapi_unprotect_failure : std::uint8_t {
  user_mismatch = 0,
  key_unavailable = 1,
  corrupt_or_tampered = 2,
  other = 3,
};

dpapi_unprotect_failure classify_dpapi_unprotect_error(
    std::uint32_t win32_code) noexcept;

}  // namespace detail

}  // namespace qcore::security
