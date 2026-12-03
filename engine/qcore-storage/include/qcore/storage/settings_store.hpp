// qcore::storage::settings_store — versioned JSON settings document with
// backup recovery and DPAPI-protected secret fields (Phase 05 PR 3,
// decision D5: plaintext JSON + DPAPI envelopes for secret-typed fields).
//
// File format: a JSON object whose first key is "schema_version"
// (positive integer). "schema_version" is reserved and cannot be written
// via set_*() (STO-09). Secret fields are stored as
// {"$qsec": "<hex DPAPI envelope>"} objects — never as plaintext.
// save() first copies the current good file to "<path>.bak" (atomically),
// then atomically replaces the main file. load() opens files without
// following symlinks/reparse points and enforces parent containment
// (STO-03), falls back to the backup when the main file is corrupt and
// reports recovered_from_backup(); when both are corrupt it fails with
// kStorageSettingsInvalid (fail-closed — the caller decides reset).
// A schema_version newer than supported fails with kStorageSchemaTooNew.
//
// Pure C++20 public header.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

#include "qcore/json/json.hpp"
#include "qcore/result.hpp"
#include "qcore/security/secret_buffer.hpp"

namespace qcore::storage {

class settings_store {
 public:
  // Loads settings from `path`. A missing file yields an empty document
  // at `supported_schema` (first-run defaults), not an error.
  // `supported_schema` must be >= 1.
  static qcore::result<settings_store> load(const std::filesystem::path& path,
                                            int supported_schema = 1);

  ~settings_store() = default;

  settings_store(const settings_store&) = delete;
  settings_store& operator=(const settings_store&) = delete;
  settings_store(settings_store&&) noexcept = default;
  settings_store& operator=(settings_store&&) noexcept = default;

  int schema_version() const noexcept { return schema_version_; }
  bool recovered_from_backup() const noexcept {
    return recovered_from_backup_;
  }

  bool has(const std::string& key) const;
  // Typed lookups return std::nullopt when the key is absent or holds a
  // different type (no swappable fallback parameters — Zero-Surprise).
  std::optional<std::string> find_string(const std::string& key) const;
  std::optional<bool> find_bool(const std::string& key) const;
  std::optional<double> find_number(const std::string& key) const;

  // Rejects empty keys, reserved keys ("schema_version"), non-finite
  // numbers, and integers outside exact JSON double range ±(2^53 - 1).
  qcore::result<void> set_string(const std::string& key, std::string value);
  qcore::result<void> set_bool(const std::string& key, bool value);
  qcore::result<void> set_number(const std::string& key, double value);
  qcore::result<void> set_integer(const std::string& key, std::int64_t value);

  // Stores `secret` DPAPI-protected (Windows; kUnsupported elsewhere).
  qcore::result<void> set_secret(
      const std::string& key, const qcore::security::secret_buffer& secret);
  // Reads a secret field. kStorageNotFound when absent; envelope/DPAPI
  // failures propagate their security error codes.
  qcore::result<qcore::security::secret_buffer> get_secret(
      const std::string& key) const;

  // Persists the document (backup-then-atomic-replace; see header note).
  qcore::result<void> save();

 private:
  settings_store(std::filesystem::path path, int schema_version,
                 qcore::json::value::object_type root, bool recovered);

  void set_value(const std::string& key, qcore::json::value value);

  std::filesystem::path path_;
  int schema_version_ = 1;
  qcore::json::value::object_type root_;
  bool recovered_from_backup_ = false;
};

}  // namespace qcore::storage
