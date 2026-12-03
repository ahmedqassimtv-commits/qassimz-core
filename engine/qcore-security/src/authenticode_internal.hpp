// Internal Authenticode helpers (lives in src/, never in public
// include/ headers). Unit tests include this header directly for the
// SEC-10 seams.
#pragma once

#include <cstdint>
#include <optional>

#include "qcore/result.hpp"
#include "qcore/security/authenticode.hpp"
#include "qcore/security/crypto.hpp"

namespace qcore::security::detail {

// SEC-10: revocation timestamp bookkeeping, decoupled from the
// verification verdict (see authenticode.cpp).
void record_revocation_success_best_effort(revocation_timestamp_store* store,
                                           std::int64_t now_utc_seconds);
std::optional<std::int64_t> read_last_revocation_success_best_effort(
    revocation_timestamp_store* store);

#ifdef _WIN32
// SEC-10: verifies EVERY Authenticode signer in the provider data
// (all nested signatures, not only signer 0): each signer and each
// certificate in its chain must be error-free, each signer's leaf
// thumbprint must match `pin`, and each countersigner (timestamp
// authority) must be error-free (its leaf is not pin-matched).
// `prov_data` is a CRYPT_PROVIDER_DATA* passed as void* so this
// header needs no Win32 types.
qcore::result<void> verify_signers_against_pin(const void* prov_data,
                                               const sha256_digest& pin);
#endif

}  // namespace qcore::security::detail
