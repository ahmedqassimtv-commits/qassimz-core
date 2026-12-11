// qcore::security::revocation_state — the revoked-key set as data: the record
// and state types, their magic/version/header, the caps, and the encode/parse
// pair (SEC-05, Issues #34 and #35).
//
// No store lives here on purpose: the store family is
// revocation_state_store in authenticode.hpp, beside the timestamp store the
// Authenticode policy already uses. Pure C++20, no platform headers.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

#include "qcore/result.hpp"
#include "qcore/security/signature.hpp"

namespace qcore::security {

inline constexpr std::array<std::uint8_t, 4> kRevocationRecordMagic{
    'Q', 'R', 'E', 'V'};
inline constexpr std::uint8_t kRevocationRecordVersion = 1;
inline constexpr std::size_t kRevocationRecordHeaderBytes = 20;
inline constexpr std::size_t kMaxRevokedKeysPerRecord = 64;

inline constexpr std::int64_t kRevocationOfflineMaxAgeSeconds =
    30LL * 24LL * 3600LL;
inline constexpr std::int64_t kRevocationMaxClockSkewSeconds = 300LL;

struct revocation_record {
    std::int64_t issued_at_utc = 0;
    std::vector<ed25519_public_key> revoked_keys;
};

struct revocation_state {
    bool has_check = false;
    std::int64_t last_check_utc = 0;
    std::vector<ed25519_public_key> revoked_keys;
};

qcore::result<std::vector<std::uint8_t>> encode_revocation_record(
    const revocation_record& record);

qcore::result<revocation_record> parse_revocation_record(
    std::span<const std::uint8_t> bytes);

qcore::result<std::vector<std::uint8_t>> encode_revocation_state(
    const revocation_state& state);

qcore::result<revocation_state> parse_revocation_state(
    std::span<const std::uint8_t> bytes);

}  // namespace qcore::security
