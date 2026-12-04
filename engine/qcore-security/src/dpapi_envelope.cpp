// Portable DPAPI envelope parser and application entropy table (Phase 05 PR 2).
#include "qcore/security/dpapi.hpp"

#include <array>
#include <cstdint>
#include <span>

#include "dpapi_internal.hpp"
#include "qcore/error.hpp"
#include "qcore/security/errors.hpp"

namespace qcore::security {
namespace {

// Application-bound DPAPI optional entropy table (rotation = add new id; old
// ids stay readable so existing envelopes continue to unprotect).
constexpr std::array<std::uint8_t, 32> kEntropyV1 = {
    0x51, 0x41, 0x53, 0x53, 0x49, 0x4D, 0x5A, 0x2D,
    0x44, 0x50, 0x41, 0x50, 0x49, 0x2D, 0x45, 0x4E,
    0x54, 0x52, 0x4F, 0x50, 0x59, 0x2D, 0x56, 0x31,
    0x2D, 0x39, 0xA4, 0xC2, 0x17, 0xE8, 0x5B, 0x01,
};

constexpr std::array<std::uint8_t, 32> kEntropyV2 = {
    0x51, 0x41, 0x53, 0x53, 0x49, 0x4D, 0x5A, 0x2D,
    0x44, 0x50, 0x41, 0x50, 0x49, 0x2D, 0x45, 0x4E,
    0x54, 0x52, 0x4F, 0x50, 0x59, 0x2D, 0x56, 0x32,
    0x2D, 0x73, 0x1F, 0x8D, 0x40, 0x9C, 0xE2, 0x02,
};

qcore::error envelope_error(const char* message) {
  return qcore::make_error(errors::kSecurityEnvelopeInvalid, message,
                           "qcore.security");
}

}  // namespace

namespace detail {

std::span<const std::uint8_t> dpapi_entropy_for_id(
    std::uint8_t entropy_id) noexcept {
  if (entropy_id == 1U) {
    return kEntropyV1;
  }
  if (entropy_id == 2U) {
    return kEntropyV2;
  }
  return {};
}

dpapi_unprotect_failure classify_dpapi_unprotect_error(
    std::uint32_t win32_code) noexcept {
  switch (win32_code) {
    case 5U:  // ERROR_ACCESS_DENIED
      return dpapi_unprotect_failure::user_mismatch;
    case 0x8009000BU:  // NTE_BAD_KEY_STATE
    case 0x80090016U:  // NTE_BAD_KEYSET
    case 0x80092004U:  // CRYPT_E_NOT_FOUND
      return dpapi_unprotect_failure::key_unavailable;
    case 13U:          // ERROR_INVALID_DATA
    case 0x80090005U:  // NTE_BAD_DATA
      return dpapi_unprotect_failure::corrupt_or_tampered;
    default:
      return dpapi_unprotect_failure::other;
  }
}

}  // namespace detail

qcore::result<dpapi_envelope_view> parse_dpapi_envelope(
    std::span<const std::uint8_t> envelope) {
  if (envelope.size() <= kDpapiEnvelopeHeaderBytes) {
    return qcore::result<dpapi_envelope_view>::err(
        envelope_error("DPAPI envelope is truncated or empty"));
  }
  if (envelope[0] != 'Q' || envelope[1] != 'S' || envelope[2] != 'E' ||
      envelope[3] != 'C') {
    return qcore::result<dpapi_envelope_view>::err(
        envelope_error("DPAPI envelope magic mismatch"));
  }
  const std::uint8_t version = envelope[4];
  if (version != kDpapiEnvelopeVersion) {
    return qcore::result<dpapi_envelope_view>::err(
        envelope_error("DPAPI envelope version unsupported"));
  }
  const std::uint8_t entropy_id = envelope[5];
  if (detail::dpapi_entropy_for_id(entropy_id).empty()) {
    return qcore::result<dpapi_envelope_view>::err(
        envelope_error("DPAPI envelope entropy_id unknown"));
  }
  if (envelope[6] != 0U || envelope[7] != 0U) {
    return qcore::result<dpapi_envelope_view>::err(
        envelope_error("DPAPI envelope reserved bytes must be zero"));
  }

  dpapi_envelope_view view{};
  view.version = version;
  view.entropy_id = entropy_id;
  view.ciphertext = envelope.subspan(kDpapiEnvelopeHeaderBytes);
  return qcore::result<dpapi_envelope_view>::ok(view);
}

}  // namespace qcore::security
