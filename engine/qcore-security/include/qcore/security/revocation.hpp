// qcore::security::revocation — runtime key revocation store and 30-day
// offline revocation-check cap (SEC-05, Issues #34 and #35).
// Public header is pure C++20: no platform or vendor headers.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <span>
#include <vector>

#include "qcore/result.hpp"
#include "qcore/security/dpapi.hpp"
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

qcore::result<void> check_revocation_freshness(
    const revocation_state& state, std::int64_t now_utc,
    std::int64_t max_age_seconds = kRevocationOfflineMaxAgeSeconds,
    std::int64_t max_clock_skew_seconds = kRevocationMaxClockSkewSeconds);

class revocation_store {
public:
    revocation_store() = default;
    revocation_store(const revocation_store&) = delete;
    revocation_store& operator=(const revocation_store&) = delete;
    revocation_store(revocation_store&&) = delete;
    revocation_store& operator=(revocation_store&&) = delete;
    virtual ~revocation_store() = default;

    virtual qcore::result<revocation_state> load() const = 0;
    virtual qcore::result<void> save(const revocation_state& state) = 0;
};

class in_memory_revocation_store final : public revocation_store {
public:
    qcore::result<revocation_state> load() const override;
    qcore::result<void> save(const revocation_state& state) override;

private:
    mutable std::mutex mutex_;
    revocation_state state_;
};

class dpapi_file_revocation_store final : public revocation_store {
public:
    explicit dpapi_file_revocation_store(
        std::filesystem::path file_path,
        std::uint8_t entropy_id = kDpapiDefaultEntropyId);

    qcore::result<revocation_state> load() const override;
    qcore::result<void> save(const revocation_state& state) override;

private:
    mutable std::mutex mutex_;
    std::filesystem::path file_path_;
    std::uint8_t entropy_id_;
};

qcore::result<void> ingest_revocation_payload(
    const signed_payload_request& request, rollback_guard& guard,
    revocation_store& store, std::int64_t now_utc);

qcore::result<void> verify_pinned_payload_with_revocation(
    const signed_payload_request& request, const rollback_guard& guard,
    const revocation_store& store, std::int64_t now_utc);

qcore::result<void> verify_and_commit_pinned_payload_with_revocation(
    const signed_payload_request& request, rollback_guard& guard,
    const revocation_store& store, std::int64_t now_utc,
    const std::function<qcore::result<void>()>& apply_fn);

}  // namespace qcore::security
