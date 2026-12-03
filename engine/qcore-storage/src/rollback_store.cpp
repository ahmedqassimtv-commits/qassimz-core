// qcore::storage::persistent_rollback_guard implementation (Phase 05 PR 4).
#include "qcore/storage/rollback_store.hpp"

#include <cmath>
#include <fstream>
#include <utility>

#include "qcore/json/json.hpp"
#include "qcore/security/dpapi.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/storage/atomic_file.hpp"
#include "qcore/storage/errors.hpp"

namespace qcore::storage {
namespace {

constexpr const char* kCategory = "storage.rollback_store";
// JSON numbers are doubles in qcore-json; counters beyond 2^53 cannot be
// represented exactly and are rejected instead of silently rounded.
constexpr double kMaxExactJsonInteger = 9007199254740991.0;  // 2^53 - 1

qcore::error corrupt(std::string message) {
  return qcore::make_error(errors::kStorageCorrupt, std::move(message),
                           kCategory);
}

bool valid_payload_type_id(std::string_view payload_type) {
  if (payload_type.empty() || payload_type.size() > 64) {
    return false;
  }
  for (const char c : payload_type) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
    if (!ok) {
      return false;
    }
  }
  return true;
}

qcore::result<std::uint64_t> json_counter(const qcore::json::value& value,
                                           const char* what) {
  if (!value.is_number()) {
    return qcore::result<std::uint64_t>::err(corrupt(std::string(what) + " is not a number"));
  }
  const double number = value.as_number();
  if (number < 0 || number > kMaxExactJsonInteger ||
      std::floor(number) != number) {
    return qcore::result<std::uint64_t>::err(corrupt(std::string(what) + " is not a valid counter"));
  }
  return qcore::result<std::uint64_t>::ok(static_cast<std::uint64_t>(number));
}

}  // namespace

qcore::result<std::unique_ptr<persistent_rollback_guard>>
persistent_rollback_guard::open(const std::filesystem::path& path) {
  auto guard = std::make_unique<persistent_rollback_guard>();
  guard->path_ = path;

  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) {
    return qcore::result<std::unique_ptr<persistent_rollback_guard>>::ok(std::move(guard));  // First run: empty state.
  }

  std::ifstream input(path, std::ios::binary);
  if (!input) {
    return qcore::result<std::unique_ptr<persistent_rollback_guard>>::err(qcore::make_error(errors::kStorageIoFailed,
                             "cannot read rollback store file", kCategory));
  }
  std::vector<std::uint8_t> envelope((std::istreambuf_iterator<char>(input)),
                                     std::istreambuf_iterator<char>());
  if (input.bad()) {
    return qcore::result<std::unique_ptr<persistent_rollback_guard>>::err(qcore::make_error(errors::kStorageIoFailed,
                             "rollback store read failed", kCategory));
  }

  auto plaintext = qcore::security::dpapi_unprotect(envelope);
  if (!plaintext.has_value()) {
    // Fail-closed: a store that cannot be decrypted is never reinitialized.
    return qcore::result<std::unique_ptr<persistent_rollback_guard>>::err(corrupt("rollback store decryption failed: " +
                   plaintext.error().message));
  }
  const std::span<const std::uint8_t> bytes = plaintext.value().bytes();
  const std::string text(reinterpret_cast<const char*>(bytes.data()),
                         bytes.size());
  auto parsed = qcore::json::parse(text);
  if (!parsed.has_value()) {
    return qcore::result<std::unique_ptr<persistent_rollback_guard>>::err(corrupt("rollback store JSON invalid: " +
                   parsed.error().message));
  }
  const qcore::json::value& root = parsed.value();
  if (!root.is_object()) {
    return qcore::result<std::unique_ptr<persistent_rollback_guard>>::err(corrupt("rollback store root is not an object"));
  }
  for (const auto& [key, member] : root.as_object()) {
    (void)member;
    if (key != "versions" && key != "last_revocation_check") {
      return qcore::result<std::unique_ptr<persistent_rollback_guard>>::err(corrupt("rollback store has unknown key: " + key));
    }
  }
  const qcore::json::value* versions = root.find("versions");
  const qcore::json::value* revocation = root.find("last_revocation_check");
  if (versions == nullptr || revocation == nullptr) {
    return qcore::result<std::unique_ptr<persistent_rollback_guard>>::err(corrupt("rollback store is missing required keys"));
  }
  if (!versions->is_object()) {
    return qcore::result<std::unique_ptr<persistent_rollback_guard>>::err(corrupt("rollback store versions is not an object"));
  }
  for (const auto& [type_id, counter] : versions->as_object()) {
    if (!valid_payload_type_id(type_id)) {
      return qcore::result<std::unique_ptr<persistent_rollback_guard>>::err(corrupt("rollback store has invalid payload type id"));
    }
    auto value = json_counter(counter, "version counter");
    if (!value.has_value()) {
      return qcore::result<std::unique_ptr<persistent_rollback_guard>>::err(value.error());
    }
    guard->versions_[type_id] = value.value();
  }
  auto revocation_value = json_counter(*revocation, "last_revocation_check");
  if (!revocation_value.has_value()) {
    return qcore::result<std::unique_ptr<persistent_rollback_guard>>::err(revocation_value.error());
  }
  guard->last_revocation_check_ =
      static_cast<std::int64_t>(revocation_value.value());
  return qcore::result<std::unique_ptr<persistent_rollback_guard>>::ok(std::move(guard));
}

qcore::result<void> persistent_rollback_guard::persist() const {
  qcore::json::value::object_type versions;
  for (const auto& [type_id, counter] : versions_) {
    versions.emplace_back(
        type_id, qcore::json::value::number(static_cast<double>(counter)));
  }
  qcore::json::value::object_type root;
  root.emplace_back("versions", qcore::json::value::object(std::move(versions)));
  root.emplace_back("last_revocation_check",
                    qcore::json::value::number(
                        static_cast<double>(last_revocation_check_)));
  const std::string text = qcore::json::value::object(std::move(root)).to_string();

  auto envelope = qcore::security::dpapi_protect(
      std::span<const std::uint8_t>(
          reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
  if (!envelope.has_value()) {
    return qcore::result<void>::err(envelope.error());
  }
  return write_file_atomic(path_, envelope.value());
}

qcore::result<std::uint64_t> persistent_rollback_guard::highest_seen(
    std::string_view payload_type) const {
  if (!valid_payload_type_id(payload_type)) {
    return qcore::result<std::uint64_t>::err(qcore::make_error(qcore::errors::kInvalidArgument,
                             "invalid payload type id", kCategory));
  }
  const auto it = versions_.find(payload_type);
  return qcore::result<std::uint64_t>::ok(it == versions_.end() ? std::uint64_t{0} : it->second);
}

qcore::result<void> persistent_rollback_guard::record_seen(
    std::string_view payload_type, std::uint64_t version) {
  if (!valid_payload_type_id(payload_type)) {
    return qcore::result<void>::err(qcore::make_error(qcore::errors::kInvalidArgument,
                             "invalid payload type id", kCategory));
  }
  if (version > static_cast<std::uint64_t>(kMaxExactJsonInteger)) {
    return qcore::result<void>::err(qcore::make_error(qcore::errors::kInvalidArgument,
                             "version exceeds storable counter range",
                             kCategory));
  }
  const auto it = versions_.find(payload_type);
  const std::uint64_t current = it == versions_.end() ? 0 : it->second;
  if (version <= current) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::security::errors::kSecurityRollbackRejected,
        "version " + std::to_string(version) +
            " does not exceed highest seen " + std::to_string(current),
        kCategory));
  }
  versions_[std::string(payload_type)] = version;
  auto persisted = persist();
  if (!persisted.has_value()) {
    // Roll the in-memory state back: an unpersisted record must not count.
    if (it == versions_.end()) {
      versions_.erase(std::string(payload_type));
    } else {
      it->second = current;
    }
    return qcore::result<void>::err(persisted.error());
  }
  return qcore::result<void>::ok();
}

qcore::result<void> persistent_rollback_guard::record_revocation_check(
    std::int64_t unix_seconds) {
  if (unix_seconds < 0) {
    return qcore::result<void>::err(qcore::make_error(qcore::errors::kInvalidArgument,
                             "revocation timestamp must not be negative",
                             kCategory));
  }
  if (unix_seconds < last_revocation_check_) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "revocation timestamp older than stored value rejected", kCategory));
  }
  const std::int64_t previous = last_revocation_check_;
  last_revocation_check_ = unix_seconds;
  auto persisted = persist();
  if (!persisted.has_value()) {
    last_revocation_check_ = previous;
    return qcore::result<void>::err(persisted.error());
  }
  return qcore::result<void>::ok();
}

}  // namespace qcore::storage
