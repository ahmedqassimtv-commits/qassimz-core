#include "qcore/security/revocation.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/security/errors.hpp"
#include "signature_internal.hpp"

namespace qcore::security {

namespace {

inline constexpr std::array<std::uint8_t, 4> kRevocationStateMagic{
    'Q', 'R', 'V', 'S'};
inline constexpr std::uint8_t kRevocationStateVersion = 1;
inline constexpr std::size_t kRevocationStateHeaderBytes = 20;
inline constexpr std::size_t kMaxPersistedStoreBytes =
    std::size_t{64} * std::size_t{1024};

qcore::error make_error(int code, std::string message) {
  return qcore::error{code, std::move(message)};
}

bool is_all_zero_key(const ed25519_public_key& key) noexcept {
  return std::all_of(key.begin(), key.end(),
                     [](std::uint8_t byte) { return byte == 0; });
}

bool contains_key(const std::vector<ed25519_public_key>& list,
                  const ed25519_public_key& key) noexcept {
  return std::find(list.begin(), list.end(), key) != list.end();
}

void write_u32_le(std::vector<std::uint8_t>& out, std::uint32_t value) {
  out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((value >> 24U) & 0xFFU));
}

std::uint32_t read_u32_le(std::span<const std::uint8_t> bytes,
                          std::size_t offset) noexcept {
  return static_cast<std::uint32_t>(bytes[offset]) |
         (static_cast<std::uint32_t>(bytes[offset + 1]) << 8U) |
         (static_cast<std::uint32_t>(bytes[offset + 2]) << 16U) |
         (static_cast<std::uint32_t>(bytes[offset + 3]) << 24U);
}

void write_i64_le(std::vector<std::uint8_t>& out, std::int64_t value) {
  const auto raw = static_cast<std::uint64_t>(value);
  for (unsigned int shift = 0; shift < 64U; shift += 8U) {
    out.push_back(static_cast<std::uint8_t>((raw >> shift) & 0xFFULL));
  }
}

std::int64_t read_i64_le(std::span<const std::uint8_t> bytes,
                         std::size_t offset) noexcept {
  std::uint64_t raw = 0;
  for (std::size_t i = 0; i < 8; ++i) {
    raw |= static_cast<std::uint64_t>(bytes[offset + i])
           << (static_cast<unsigned int>(i) * 8U);
  }
  return static_cast<std::int64_t>(raw);
}

qcore::result<std::vector<ed25519_public_key>> build_merged_revoked_list(
    std::span<const ed25519_public_key> base_revoked,
    std::span<const ed25519_public_key> extra_revoked) {
  std::vector<ed25519_public_key> merged;
  merged.reserve(base_revoked.size() + extra_revoked.size());
  for (const auto& key : base_revoked) {
    if (!is_all_zero_key(key) && !contains_key(merged, key)) {
      merged.push_back(key);
    }
  }
  for (const auto& key : extra_revoked) {
    if (is_all_zero_key(key)) {
      return qcore::result<std::vector<ed25519_public_key>>::err(make_error(
          qcore::errors::kInvalidArgument,
          "revocation store contains an all-zero public key"));
    }
    if (!contains_key(merged, key)) {
      merged.push_back(key);
    }
  }
  return qcore::result<std::vector<ed25519_public_key>>::ok(std::move(merged));
}

}  // namespace

qcore::result<std::vector<std::uint8_t>> encode_revocation_record(
    const revocation_record& record) {
  if (record.issued_at_utc <= 0) {
    return qcore::result<std::vector<std::uint8_t>>::err(make_error(
        qcore::errors::kInvalidArgument,
        "revocation record issued_at_utc must be positive"));
  }
  std::vector<ed25519_public_key> unique_keys;
  unique_keys.reserve(record.revoked_keys.size());
  for (const auto& key : record.revoked_keys) {
    if (is_all_zero_key(key)) {
      return qcore::result<std::vector<std::uint8_t>>::err(make_error(
          qcore::errors::kInvalidArgument,
          "revocation record cannot contain an all-zero public key"));
    }
    if (!contains_key(unique_keys, key)) {
      unique_keys.push_back(key);
    }
  }
  if (unique_keys.size() > kMaxRevokedKeysPerRecord) {
    return qcore::result<std::vector<std::uint8_t>>::err(make_error(
        qcore::errors::kInvalidArgument,
        "revocation record exceeds maximum revoked key count"));
  }

  std::vector<std::uint8_t> out;
  out.reserve(kRevocationRecordHeaderBytes +
              (unique_keys.size() * kEd25519PublicKeyBytes));
  out.insert(out.end(), kRevocationRecordMagic.begin(),
             kRevocationRecordMagic.end());
  out.push_back(kRevocationRecordVersion);
  out.push_back(0);
  out.push_back(0);
  out.push_back(0);
  write_i64_le(out, record.issued_at_utc);
  write_u32_le(out, static_cast<std::uint32_t>(unique_keys.size()));
  for (const auto& key : unique_keys) {
    out.insert(out.end(), key.begin(), key.end());
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
}

qcore::result<revocation_record> parse_revocation_record(
    std::span<const std::uint8_t> bytes) {
  if (bytes.size() < kRevocationRecordHeaderBytes) {
    return qcore::result<revocation_record>::err(make_error(
        errors::kSecurityEnvelopeInvalid, "revocation record is truncated"));
  }
  if (!std::equal(kRevocationRecordMagic.begin(), kRevocationRecordMagic.end(),
                  bytes.begin())) {
    return qcore::result<revocation_record>::err(make_error(
        errors::kSecurityEnvelopeInvalid, "invalid revocation record magic"));
  }
  if (bytes[4] != kRevocationRecordVersion) {
    return qcore::result<revocation_record>::err(make_error(
        errors::kSecurityEnvelopeInvalid,
        "unsupported revocation record version"));
  }
  if (bytes[5] != 0 || bytes[6] != 0 || bytes[7] != 0) {
    return qcore::result<revocation_record>::err(make_error(
        errors::kSecurityEnvelopeInvalid,
        "non-zero reserved bytes in revocation record header"));
  }

  const std::int64_t issued_at = read_i64_le(bytes, 8);
  if (issued_at <= 0) {
    return qcore::result<revocation_record>::err(make_error(
        errors::kSecurityEnvelopeInvalid,
        "revocation record issued_at_utc must be positive"));
  }
  const std::size_t key_count = static_cast<std::size_t>(read_u32_le(bytes, 16));
  if (key_count > kMaxRevokedKeysPerRecord) {
    return qcore::result<revocation_record>::err(make_error(
        errors::kSecurityEnvelopeInvalid,
        "revocation record key count exceeds limit"));
  }
  const std::size_t expected_size =
      kRevocationRecordHeaderBytes + (key_count * kEd25519PublicKeyBytes);
  if (bytes.size() != expected_size) {
    return qcore::result<revocation_record>::err(make_error(
        errors::kSecurityEnvelopeInvalid,
        "revocation record length does not match key count"));
  }

  revocation_record record;
  record.issued_at_utc = issued_at;
  record.revoked_keys.reserve(key_count);
  for (std::size_t i = 0; i < key_count; ++i) {
    ed25519_public_key key{};
    const std::size_t offset =
        kRevocationRecordHeaderBytes + (i * kEd25519PublicKeyBytes);
    std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                kEd25519PublicKeyBytes, key.begin());
    if (is_all_zero_key(key)) {
      return qcore::result<revocation_record>::err(make_error(
          errors::kSecurityEnvelopeInvalid,
          "revocation record contains an all-zero public key"));
    }
    if (!contains_key(record.revoked_keys, key)) {
      record.revoked_keys.push_back(key);
    }
  }
  return qcore::result<revocation_record>::ok(std::move(record));
}

qcore::result<std::vector<std::uint8_t>> encode_revocation_state(
    const revocation_state& state) {
  if (state.has_check && state.last_check_utc <= 0) {
    return qcore::result<std::vector<std::uint8_t>>::err(make_error(
        qcore::errors::kInvalidArgument,
        "revocation state last_check_utc must be positive when has_check is true"));
  }
  std::vector<ed25519_public_key> unique_keys;
  unique_keys.reserve(state.revoked_keys.size());
  for (const auto& key : state.revoked_keys) {
    if (is_all_zero_key(key)) {
      return qcore::result<std::vector<std::uint8_t>>::err(make_error(
          qcore::errors::kInvalidArgument,
          "revocation state cannot contain an all-zero public key"));
    }
    if (!contains_key(unique_keys, key)) {
      unique_keys.push_back(key);
    }
  }
  if (unique_keys.size() > kMaxRevokedKeysPerRecord) {
    return qcore::result<std::vector<std::uint8_t>>::err(make_error(
        qcore::errors::kInvalidArgument,
        "revocation state exceeds maximum revoked key count"));
  }

  std::vector<std::uint8_t> out;
  out.reserve(kRevocationStateHeaderBytes +
              (unique_keys.size() * kEd25519PublicKeyBytes));
  out.insert(out.end(), kRevocationStateMagic.begin(),
             kRevocationStateMagic.end());
  out.push_back(kRevocationStateVersion);
  out.push_back(state.has_check ? std::uint8_t{1} : std::uint8_t{0});
  out.push_back(0);
  out.push_back(0);
  write_i64_le(out, state.has_check ? state.last_check_utc : 0);
  write_u32_le(out, static_cast<std::uint32_t>(unique_keys.size()));
  for (const auto& key : unique_keys) {
    out.insert(out.end(), key.begin(), key.end());
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
}

qcore::result<revocation_state> parse_revocation_state(
    std::span<const std::uint8_t> bytes) {
  if (bytes.size() < kRevocationStateHeaderBytes) {
    return qcore::result<revocation_state>::err(make_error(
        errors::kSecurityEnvelopeInvalid, "revocation state is truncated"));
  }
  if (!std::equal(kRevocationStateMagic.begin(), kRevocationStateMagic.end(),
                  bytes.begin())) {
    return qcore::result<revocation_state>::err(make_error(
        errors::kSecurityEnvelopeInvalid, "invalid revocation state magic"));
  }
  if (bytes[4] != kRevocationStateVersion) {
    return qcore::result<revocation_state>::err(make_error(
        errors::kSecurityEnvelopeInvalid,
        "unsupported revocation state version"));
  }
  if (bytes[5] > 1 || bytes[6] != 0 || bytes[7] != 0) {
    return qcore::result<revocation_state>::err(make_error(
        errors::kSecurityEnvelopeInvalid,
        "invalid flags or reserved bytes in revocation state"));
  }

  const bool has_check = bytes[5] == 1;
  const std::int64_t last_check = read_i64_le(bytes, 8);
  if (has_check && last_check <= 0) {
    return qcore::result<revocation_state>::err(make_error(
        errors::kSecurityEnvelopeInvalid,
        "revocation state timestamp must be positive"));
  }
  if (!has_check && last_check != 0) {
    return qcore::result<revocation_state>::err(make_error(
        errors::kSecurityEnvelopeInvalid,
        "revocation state timestamp must be zero when has_check is false"));
  }
  const std::size_t key_count = static_cast<std::size_t>(read_u32_le(bytes, 16));
  if (key_count > kMaxRevokedKeysPerRecord) {
    return qcore::result<revocation_state>::err(make_error(
        errors::kSecurityEnvelopeInvalid,
        "revocation state key count exceeds limit"));
  }
  const std::size_t expected_size =
      kRevocationStateHeaderBytes + (key_count * kEd25519PublicKeyBytes);
  if (bytes.size() != expected_size) {
    return qcore::result<revocation_state>::err(make_error(
        errors::kSecurityEnvelopeInvalid,
        "revocation state length does not match key count"));
  }

  revocation_state state;
  state.has_check = has_check;
  state.last_check_utc = last_check;
  state.revoked_keys.reserve(key_count);
  for (std::size_t i = 0; i < key_count; ++i) {
    ed25519_public_key key{};
    const std::size_t offset =
        kRevocationStateHeaderBytes + (i * kEd25519PublicKeyBytes);
    std::copy_n(bytes.begin() + static_cast<std::ptrdiff_t>(offset),
                kEd25519PublicKeyBytes, key.begin());
    if (is_all_zero_key(key)) {
      return qcore::result<revocation_state>::err(make_error(
          errors::kSecurityEnvelopeInvalid,
          "revocation state contains an all-zero public key"));
    }
    if (!contains_key(state.revoked_keys, key)) {
      state.revoked_keys.push_back(key);
    }
  }
  return qcore::result<revocation_state>::ok(std::move(state));
}

qcore::result<void> check_revocation_freshness(
    const revocation_state& state, std::int64_t now_utc,
    std::int64_t max_age_seconds, std::int64_t max_clock_skew_seconds) {
  if (max_age_seconds <= 0 || max_clock_skew_seconds < 0) {
    return qcore::result<void>::err(make_error(
        qcore::errors::kInvalidArgument,
        "invalid revocation freshness policy thresholds"));
  }
  if (!state.has_check || state.last_check_utc <= 0 || now_utc <= 0) {
    return qcore::result<void>::err(make_error(
        errors::kSecurityRevocationStale,
        "no successful revocation check recorded"));
  }
  if (now_utc < state.last_check_utc) {
    const std::int64_t skew = state.last_check_utc - now_utc;
    if (skew > max_clock_skew_seconds) {
      return qcore::result<void>::err(make_error(
          errors::kSecurityRevocationStale,
          "system clock moved backward beyond revocation skew tolerance"));
    }
    return qcore::result<void>::ok();
  }
  const std::int64_t age = now_utc - state.last_check_utc;
  if (age > max_age_seconds) {
    return qcore::result<void>::err(make_error(
        errors::kSecurityRevocationStale,
        "offline revocation check exceeded 30-day cap"));
  }
  return qcore::result<void>::ok();
}

qcore::result<revocation_state> in_memory_revocation_store::load() const {
  std::scoped_lock lock(mutex_);
  return qcore::result<revocation_state>::ok(state_);
}

qcore::result<void> in_memory_revocation_store::save(
    const revocation_state& state) {
  auto encoded = encode_revocation_state(state);
  if (!encoded.has_value()) {
    return qcore::result<void>::err(std::move(encoded).take_error());
  }
  std::scoped_lock lock(mutex_);
  state_ = state;
  return qcore::result<void>::ok();
}

dpapi_file_revocation_store::dpapi_file_revocation_store(
    std::filesystem::path file_path, std::uint8_t entropy_id)
    : file_path_(std::move(file_path)), entropy_id_(entropy_id) {}

qcore::result<revocation_state> dpapi_file_revocation_store::load() const {
  std::scoped_lock lock(mutex_);
  std::error_code ec;
  if (!std::filesystem::exists(file_path_, ec)) {
    if (ec) {
      return qcore::result<revocation_state>::err(make_error(
          errors::kSecurityDpapiFailed,
          "failed to query revocation store path"));
    }
    return qcore::result<revocation_state>::ok(revocation_state{});
  }

  const auto file_size = std::filesystem::file_size(file_path_, ec);
  if (ec || file_size == 0 || file_size > kMaxPersistedStoreBytes) {
    return qcore::result<revocation_state>::err(make_error(
        errors::kSecurityEnvelopeInvalid,
        "revocation store file has invalid size"));
  }

  std::ifstream ifs(file_path_, std::ios::binary);
  if (!ifs.is_open()) {
    return qcore::result<revocation_state>::err(make_error(
        errors::kSecurityDpapiFailed,
        "failed to open revocation store file"));
  }
  std::vector<std::uint8_t> envelope(static_cast<std::size_t>(file_size));
  ifs.read(reinterpret_cast<char*>(envelope.data()),
           static_cast<std::streamsize>(envelope.size()));
  if (!ifs || static_cast<std::size_t>(ifs.gcount()) != envelope.size()) {
    return qcore::result<revocation_state>::err(make_error(
        errors::kSecurityDpapiFailed,
        "failed to read revocation store file"));
  }

  auto plaintext = dpapi_unprotect(envelope);
  if (!plaintext.has_value()) {
    return qcore::result<revocation_state>::err(std::move(plaintext).take_error());
  }
  return parse_revocation_state(plaintext.value().bytes());
}

qcore::result<void> dpapi_file_revocation_store::save(
    const revocation_state& state) {
  auto encoded = encode_revocation_state(state);
  if (!encoded.has_value()) {
    return qcore::result<void>::err(std::move(encoded).take_error());
  }
  auto envelope = dpapi_protect(encoded.value(), entropy_id_);
  if (!envelope.has_value()) {
    return qcore::result<void>::err(std::move(envelope).take_error());
  }

  std::scoped_lock lock(mutex_);
  std::error_code ec;
  if (file_path_.has_parent_path()) {
    std::filesystem::create_directories(file_path_.parent_path(), ec);
    if (ec) {
      return qcore::result<void>::err(make_error(
          errors::kSecurityDpapiFailed,
          "failed to create revocation store directory"));
    }
  }

  auto tmp_path = file_path_;
  tmp_path += ".tmp";
  {
    std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
      return qcore::result<void>::err(make_error(
          errors::kSecurityDpapiFailed,
          "failed to open temporary revocation store file"));
    }
    const auto& bytes = envelope.value();
    ofs.write(reinterpret_cast<const char*>(bytes.data()),
              static_cast<std::streamsize>(bytes.size()));
    ofs.flush();
    if (!ofs) {
      return qcore::result<void>::err(make_error(
          errors::kSecurityDpapiFailed,
          "failed to write temporary revocation store file"));
    }
  }

  std::filesystem::rename(tmp_path, file_path_, ec);
  if (ec) {
    std::error_code rm_ec;
    std::filesystem::remove(tmp_path, rm_ec);
    return qcore::result<void>::err(make_error(
        errors::kSecurityDpapiFailed,
        "failed to commit revocation store file"));
  }
  return qcore::result<void>::ok();
}

namespace detail {

qcore::result<void> ingest_revocation_with_key(
    const signed_payload_request& request,
    const ed25519_public_key& revocation_key, rollback_guard& guard,
    revocation_store& store, std::int64_t now_utc) {
  if (now_utc <= 0) {
    return qcore::result<void>::err(make_error(
        qcore::errors::kInvalidArgument,
        "now_utc must be positive when ingesting revocation payload"));
  }
  auto verified = verify_revocation_with_key(request, revocation_key, guard);
  if (!verified.has_value()) {
    return verified;
  }
  auto parsed = parse_revocation_record(request.payload);
  if (!parsed.has_value()) {
    return qcore::result<void>::err(std::move(parsed).take_error());
  }
  const revocation_record record = std::move(parsed).take_value();
  if (record.issued_at_utc > now_utc &&
      (record.issued_at_utc - now_utc) > kRevocationMaxClockSkewSeconds) {
    return qcore::result<void>::err(make_error(
        errors::kSecurityRevocationStale,
        "revocation record issued_at_utc is too far in the future"));
  }

  auto loaded = store.load();
  if (!loaded.has_value()) {
    return qcore::result<void>::err(std::move(loaded).take_error());
  }
  revocation_state next_state = std::move(loaded).take_value();
  for (const auto& key : record.revoked_keys) {
    if (!contains_key(next_state.revoked_keys, key)) {
      if (next_state.revoked_keys.size() >= kMaxRevokedKeysPerRecord) {
        return qcore::result<void>::err(make_error(
            qcore::errors::kInvalidArgument,
            "revocation store reached maximum revoked key capacity"));
      }
      next_state.revoked_keys.push_back(key);
    }
  }
  next_state.last_check_utc = next_state.has_check
                                  ? std::max(next_state.last_check_utc, now_utc)
                                  : now_utc;
  next_state.has_check = true;

  auto recorded = guard.record_seen(request.payload_type, request.version);
  if (!recorded.has_value()) {
    return recorded;
  }
  return store.save(next_state);
}

qcore::result<void> verify_payload_with_keys_and_revocation(
    const signed_payload_request& request, const key_lists& keys,
    const rollback_guard& guard, const revocation_store& store,
    std::int64_t now_utc) {
  if (request.payload_type == "revocation") {
    return qcore::result<void>::err(make_error(
        qcore::errors::kInvalidArgument,
        "revocation payloads must be verified with verify_revocation_payload"));
  }
  auto loaded = store.load();
  if (!loaded.has_value()) {
    return qcore::result<void>::err(std::move(loaded).take_error());
  }
  const revocation_state state = std::move(loaded).take_value();
  auto freshness = check_revocation_freshness(state, now_utc);
  if (!freshness.has_value()) {
    return freshness;
  }
  auto merged_revoked =
      build_merged_revoked_list(keys.revoked, state.revoked_keys);
  if (!merged_revoked.has_value()) {
    return qcore::result<void>::err(std::move(merged_revoked).take_error());
  }
  const auto revoked_vec = std::move(merged_revoked).take_value();
  return verify_payload_with_keys(
      request, key_lists{keys.accepted, revoked_vec}, guard);
}

qcore::result<void> verify_and_commit_with_keys_and_revocation(
    const signed_payload_request& request, const key_lists& keys,
    rollback_guard& guard, const revocation_store& store,
    std::int64_t now_utc,
    const std::function<qcore::result<void>()>& apply_fn) {
  if (request.payload_type == "revocation") {
    return qcore::result<void>::err(make_error(
        qcore::errors::kInvalidArgument,
        "revocation payloads must be verified with verify_revocation_payload"));
  }
  auto loaded = store.load();
  if (!loaded.has_value()) {
    return qcore::result<void>::err(std::move(loaded).take_error());
  }
  const revocation_state state = std::move(loaded).take_value();
  auto freshness = check_revocation_freshness(state, now_utc);
  if (!freshness.has_value()) {
    return freshness;
  }
  auto merged_revoked =
      build_merged_revoked_list(keys.revoked, state.revoked_keys);
  if (!merged_revoked.has_value()) {
    return qcore::result<void>::err(std::move(merged_revoked).take_error());
  }
  const auto revoked_vec = std::move(merged_revoked).take_value();
  return verify_and_commit_with_keys(
      request, key_lists{keys.accepted, revoked_vec}, guard, apply_fn);
}

}  // namespace detail

qcore::result<void> ingest_revocation_payload(
    const signed_payload_request& request, rollback_guard& guard,
    revocation_store& store, std::int64_t now_utc) {
  if (now_utc <= 0) {
    return qcore::result<void>::err(make_error(
        qcore::errors::kInvalidArgument,
        "now_utc must be positive when ingesting revocation payload"));
  }
  auto verified = verify_revocation_payload(request, guard);
  if (!verified.has_value()) {
    return verified;
  }
  auto parsed = parse_revocation_record(request.payload);
  if (!parsed.has_value()) {
    return qcore::result<void>::err(std::move(parsed).take_error());
  }
  const revocation_record record = std::move(parsed).take_value();
  if (record.issued_at_utc > now_utc &&
      (record.issued_at_utc - now_utc) > kRevocationMaxClockSkewSeconds) {
    return qcore::result<void>::err(make_error(
        errors::kSecurityRevocationStale,
        "revocation record issued_at_utc is too far in the future"));
  }

  auto loaded = store.load();
  if (!loaded.has_value()) {
    return qcore::result<void>::err(std::move(loaded).take_error());
  }
  revocation_state next_state = std::move(loaded).take_value();
  for (const auto& key : record.revoked_keys) {
    if (!contains_key(next_state.revoked_keys, key)) {
      if (next_state.revoked_keys.size() >= kMaxRevokedKeysPerRecord) {
        return qcore::result<void>::err(make_error(
            qcore::errors::kInvalidArgument,
            "revocation store reached maximum revoked key capacity"));
      }
      next_state.revoked_keys.push_back(key);
    }
  }
  next_state.last_check_utc = next_state.has_check
                                  ? std::max(next_state.last_check_utc, now_utc)
                                  : now_utc;
  next_state.has_check = true;

  auto recorded = guard.record_seen(request.payload_type, request.version);
  if (!recorded.has_value()) {
    return recorded;
  }
  return store.save(next_state);
}

qcore::result<void> verify_pinned_payload_with_revocation(
    const signed_payload_request& request, const rollback_guard& guard,
    const revocation_store& store, std::int64_t now_utc) {
  return detail::verify_payload_with_keys_and_revocation(
      request, detail::production_key_lists(), guard, store, now_utc);
}

qcore::result<void> verify_and_commit_pinned_payload_with_revocation(
    const signed_payload_request& request, rollback_guard& guard,
    const revocation_store& store, std::int64_t now_utc,
    const std::function<qcore::result<void>()>& apply_fn) {
  return detail::verify_and_commit_with_keys_and_revocation(
      request, detail::production_key_lists(), guard, store, now_utc, apply_fn);
}

}  // namespace qcore::security
