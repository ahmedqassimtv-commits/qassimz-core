// qcore::storage::settings_store implementation (Phase 05 PR 3).
#include "qcore/storage/settings_store.hpp"

#include <cmath>
#include <fstream>
#include <sstream>

#include "qcore/error.hpp"
#include "qcore/security/dpapi.hpp"
#include "qcore/storage/atomic_file.hpp"
#include "qcore/storage/errors.hpp"

namespace qcore::storage {
namespace {

qcore::error settings_error(int code, const std::string& message) {
  return qcore::error{code, message, "storage.settings"};
}

std::string to_hex(std::span<const std::uint8_t> data) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(data.size() * 2);
  for (const std::uint8_t byte : data) {
    out.push_back(kHex[byte >> 4U]);
    out.push_back(kHex[byte & 0xFU]);
  }
  return out;
}

int hex_digit(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return c - 'a' + 10;
  }
  if (c >= 'A' && c <= 'F') {
    return c - 'A' + 10;
  }
  return -1;
}

qcore::result<std::vector<std::uint8_t>> from_hex(const std::string& text) {
  if (text.size() % 2 != 0) {
    return qcore::result<std::vector<std::uint8_t>>::err(settings_error(
        errors::kStorageSettingsInvalid, "odd-length hex in secret field"));
  }
  std::vector<std::uint8_t> out;
  out.reserve(text.size() / 2);
  for (std::size_t i = 0; i < text.size(); i += 2) {
    const int hi = hex_digit(text[i]);
    const int lo = hex_digit(text[i + 1]);
    if (hi < 0 || lo < 0) {
      return qcore::result<std::vector<std::uint8_t>>::err(settings_error(
          errors::kStorageSettingsInvalid, "bad hex in secret field"));
    }
    out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
}

qcore::result<std::string> read_text_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return qcore::result<std::string>::err(settings_error(
        errors::kStorageIoFailed, "cannot read settings file"));
  }
  std::ostringstream buffer;
  buffer << in.rdbuf();
  return qcore::result<std::string>::ok(buffer.str());
}

struct loaded_document {
  int schema_version;
  qcore::json::value::object_type root;
};

qcore::result<loaded_document> parse_document(const std::string& text,
                                              int supported_schema) {
  auto parsed = qcore::json::parse(text);
  if (!parsed.has_value()) {
    return qcore::result<loaded_document>::err(settings_error(
        errors::kStorageSettingsInvalid,
        "settings JSON invalid: " + parsed.error().message));
  }
  const qcore::json::value& doc = parsed.value();
  if (!doc.is_object()) {
    return qcore::result<loaded_document>::err(settings_error(
        errors::kStorageSettingsInvalid, "settings root is not an object"));
  }
  int version = 1;
  const qcore::json::value* version_field = doc.find("schema_version");
  if (version_field != nullptr) {
    if (!version_field->is_number() ||
        std::trunc(version_field->as_number()) != version_field->as_number()) {
      return qcore::result<loaded_document>::err(settings_error(
          errors::kStorageSettingsInvalid,
          "schema_version is not an integer"));
    }
    version = static_cast<int>(version_field->as_number());
  }
  if (version > supported_schema) {
    return qcore::result<loaded_document>::err(settings_error(
        errors::kStorageSchemaTooNew,
        "settings schema_version " + std::to_string(version) +
            " is newer than supported " + std::to_string(supported_schema)));
  }
  return qcore::result<loaded_document>::ok(
      loaded_document{version, doc.as_object()});
}

std::filesystem::path backup_path(const std::filesystem::path& path) {
  std::filesystem::path bak = path;
  bak += ".bak";
  return bak;
}

}  // namespace

settings_store::settings_store(std::filesystem::path path, int schema_version,
                               qcore::json::value::object_type root,
                               bool recovered)
    : path_(std::move(path)),
      schema_version_(schema_version),
      root_(std::move(root)),
      recovered_from_backup_(recovered) {}

qcore::result<settings_store> settings_store::load(
    const std::filesystem::path& path, int supported_schema) {
  std::error_code ec;
  if (!std::filesystem::exists(path, ec)) {
    return qcore::result<settings_store>::ok(settings_store(
        path, supported_schema, qcore::json::value::object_type{}, false));
  }
  auto text = read_text_file(path);
  if (!text.has_value()) {
    return qcore::result<settings_store>::err(text.error());
  }
  auto doc = parse_document(text.value(), supported_schema);
  if (doc.has_value()) {
    auto value = std::move(doc).take_value();
    return qcore::result<settings_store>::ok(settings_store(
        path, value.schema_version, std::move(value.root), false));
  }
  if (doc.error().code == errors::kStorageSchemaTooNew) {
    return qcore::result<settings_store>::err(doc.error());
  }
  // Corrupt main file: fall back to the backup.
  const std::filesystem::path bak = backup_path(path);
  if (!std::filesystem::exists(bak, ec)) {
    return qcore::result<settings_store>::err(doc.error());
  }
  auto bak_text = read_text_file(bak);
  if (!bak_text.has_value()) {
    return qcore::result<settings_store>::err(doc.error());
  }
  auto bak_doc = parse_document(bak_text.value(), supported_schema);
  if (!bak_doc.has_value()) {
    return qcore::result<settings_store>::err(doc.error());
  }
  auto value = std::move(bak_doc).take_value();
  return qcore::result<settings_store>::ok(settings_store(
      path, value.schema_version, std::move(value.root), true));
}

bool settings_store::has(const std::string& key) const {
  for (const auto& member : root_) {
    if (member.first == key) {
      return true;
    }
  }
  return false;
}

std::optional<std::string> settings_store::find_string(
    const std::string& key) const {
  for (const auto& member : root_) {
    if (member.first == key && member.second.is_string()) {
      return member.second.as_string();
    }
  }
  return std::nullopt;
}

std::optional<bool> settings_store::find_bool(const std::string& key) const {
  for (const auto& member : root_) {
    if (member.first == key && member.second.is_boolean()) {
      return member.second.as_boolean();
    }
  }
  return std::nullopt;
}

std::optional<double> settings_store::find_number(
    const std::string& key) const {
  for (const auto& member : root_) {
    if (member.first == key && member.second.is_number()) {
      return member.second.as_number();
    }
  }
  return std::nullopt;
}

void settings_store::set_value(const std::string& key,
                               qcore::json::value value) {
  for (auto& member : root_) {
    if (member.first == key) {
      member.second = std::move(value);
      return;
    }
  }
  root_.emplace_back(key, std::move(value));
}

void settings_store::set_string(const std::string& key, std::string value) {
  set_value(key, qcore::json::value::string(std::move(value)));
}

void settings_store::set_bool(const std::string& key, bool value) {
  set_value(key, qcore::json::value::boolean(value));
}

void settings_store::set_number(const std::string& key, double value) {
  set_value(key, qcore::json::value::number(value));
}

void settings_store::set_integer(const std::string& key, std::int64_t value) {
  set_value(key, qcore::json::value::integer(value));
}

qcore::result<void> settings_store::set_secret(
    const std::string& key, const qcore::security::secret_buffer& secret) {
  auto envelope = qcore::security::dpapi_protect(secret.bytes());
  if (!envelope.has_value()) {
    return qcore::result<void>::err(envelope.error());
  }
  qcore::json::value::object_type holder;
  holder.emplace_back(
      "$qsec", qcore::json::value::string(to_hex(envelope.value())));
  set_value(key, qcore::json::value::object(std::move(holder)));
  return qcore::result<void>::ok();
}

qcore::result<qcore::security::secret_buffer> settings_store::get_secret(
    const std::string& key) const {
  for (const auto& member : root_) {
    if (member.first != key) {
      continue;
    }
    if (!member.second.is_object()) {
      return qcore::result<qcore::security::secret_buffer>::err(
          settings_error(errors::kStorageSettingsInvalid,
                         "secret field is not a $qsec object"));
    }
    const qcore::json::value* hex = member.second.find("$qsec");
    if (hex == nullptr || !hex->is_string()) {
      return qcore::result<qcore::security::secret_buffer>::err(
          settings_error(errors::kStorageSettingsInvalid,
                         "secret field missing $qsec envelope"));
    }
    auto envelope = from_hex(hex->as_string());
    if (!envelope.has_value()) {
      return qcore::result<qcore::security::secret_buffer>::err(
          envelope.error());
    }
    return qcore::security::dpapi_unprotect(envelope.value());
  }
  return qcore::result<qcore::security::secret_buffer>::err(settings_error(
      errors::kStorageNotFound, "secret field not present"));
}

qcore::result<void> settings_store::save() {
  // Serialize with schema_version first, then the stored keys in order.
  qcore::json::value::object_type out;
  out.emplace_back("schema_version",
                   qcore::json::value::integer(schema_version_));
  for (const auto& member : root_) {
    if (member.first != "schema_version") {
      out.push_back(member);
    }
  }
  const std::string text = qcore::json::value::object(std::move(out)).to_string();

  // Preserve the current good file as the backup before replacing it.
  std::error_code ec;
  if (std::filesystem::exists(path_, ec)) {
    auto current = read_text_file(path_);
    if (current.has_value() &&
        parse_document(current.value(), schema_version_).has_value()) {
      auto backed_up = write_file_atomic(
          backup_path(path_),
          {reinterpret_cast<const std::uint8_t*>(current.value().data()),
           current.value().size()});
      if (!backed_up.has_value()) {
        return backed_up;
      }
    }
  }
  return write_file_atomic(
      path_, {reinterpret_cast<const std::uint8_t*>(text.data()),
              text.size()});
}

}  // namespace qcore::storage
