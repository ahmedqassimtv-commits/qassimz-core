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
// and wraps it in a versioned QSEC envelope bound to `entropy_id`.
qcore::result<std::vector<std::uint8_t>> dpapi_protect(
    std::span<const std::uint8_t> plaintext,
    std::uint8_t entropy_id = kDpapiDefaultEntropyId);

// Validates `envelope`, decrypts via Windows DPAPI CurrentUser using the
// entropy selected by `entropy_id`, and returns plaintext inside a heap-backed
// secret_buffer. OS plaintext buffers are wiped with SecureZeroMemory before
// LocalFree.
qcore::result<secret_buffer> dpapi_unprotect(
    std::span<const std::uint8_t> envelope);

}  // namespace qcore::security
