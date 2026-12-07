// qcore::storage::settings_store implementation (Phase 05 PR 3).
#include "qcore/storage/settings_store.hpp"

#include <array>
#include <cmath>
#include <limits>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#endif

#include "qcore/error.hpp"
#include "qcore/security/dpapi.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/process_hardening.hpp"
#include "qcore/storage/atomic_file.hpp"
#include "qcore/storage/errors.hpp"

namespace qcore::storage {
namespace {

constexpr const char* kCategory = "storage.settings";
constexpr std::size_t kMaxSettingsBytes = std::size_t{16} * 1024U * 1024U;
// IEEE-754 double exact integer bound: 2^53 - 1.
constexpr std::int64_t kMaxExactJsonInteger = 9007199254740991LL;

qcore::error settings_error(int code, const std::string& message) {
  return qcore::error{code, message, kCategory};
}

qcore::result<void> validate_key(const std::string& key) {
  if (key.empty()) {
    return qcore::result<void>::err(
        settings_error(qcore::errors::kInvalidArgument,
                       "settings key must not be empty"));
  }
  if (key == "schema_version") {
    return qcore::result<void>::err(
        settings_error(qcore::errors::kInvalidArgument,
                       "schema_version is a reserved settings key"));
  }
  return qcore::result<void>::ok();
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

// Reads `path` without following symlinks/reparse points and checks that
// the resolved file stays contained within its parent directory (STO-03).
qcore::result<std::string> read_text_file(const std::filesystem::path& path) {
  std::error_code ec;
  const auto status = std::filesystem::symlink_status(path, ec);
  if (ec) {
    return qcore::result<std::string>::err(settings_error(
        errors::kStorageIoFailed,
        "cannot stat settings file: " + ec.message()));
  }
  if (std::filesystem::is_symlink(status)) {
    return qcore::result<std::string>::err(qcore::error{
        qcore::security::errors::kSecurityReparsePointRejected,
        "settings file is a symlink or reparse point", kCategory});
  }

#if defined(_WIN32)
  qcore::security::open_file_options open_opts;
  open_opts.access = qcore::security::file_access::read;
  open_opts.share = qcore::security::file_share::read;
  auto opened = qcore::security::open_file_no_reparse(path, open_opts);
  if (!opened.has_value()) {
    if (opened.error().code ==
            qcore::security::errors::kSecurityReparsePointRejected ||
        opened.error().code ==
            qcore::security::errors::kSecurityPathOutsideRoot) {
      return qcore::result<std::string>::err(opened.error());
    }
    return qcore::result<std::string>::err(settings_error(
        errors::kStorageIoFailed,
        "cannot open settings file: " + opened.error().message));
  }
  const qcore::security::unique_file_handle handle =
      std::move(opened).take_value();
  const std::filesystem::path parent = path.parent_path();
  if (!parent.empty()) {
    auto within = qcore::security::is_handle_within_root(parent, handle);
    if (!within.has_value()) {
      return qcore::result<std::string>::err(within.error());
    }
    if (!within.value()) {
      return qcore::result<std::string>::err(qcore::error{
          qcore::security::errors::kSecurityPathOutsideRoot,
          "settings file escaped parent directory", kCategory});
    }
  }
  const HANDLE raw = static_cast<HANDLE>(handle.native_handle());
  LARGE_INTEGER file_size{};
  if (::GetFileSizeEx(raw, &file_size) == FALSE) {
    return qcore::result<std::string>::err(settings_error(
        errors::kStorageIoFailed, "cannot query settings file size"));
  }
  if (file_size.QuadPart < 0 ||
      static_cast<std::uint64_t>(file_size.QuadPart) > kMaxSettingsBytes) {
    return qcore::result<std::string>::err(settings_error(
        errors::kStorageIoFailed,
        "settings file exceeds maximum allowed size"));
  }
  std::string text;
  text.reserve(static_cast<std::size_t>(file_size.QuadPart));
  std::vector<char> chunk(16384);  // heap: 16 KiB on the stack trips C6262 under /analyze
  while (true) {
    DWORD bytes_read = 0;
    if (::ReadFile(raw, chunk.data(), static_cast<DWORD>(chunk.size()),
                   &bytes_read, nullptr) == FALSE) {
      return qcore::result<std::string>::err(
          settings_error(errors::kStorageIoFailed, "settings read failed"));
    }
    if (bytes_read == 0U) {
      break;
    }
    if (text.size() + static_cast<std::size_t>(bytes_read) >
        kMaxSettingsBytes) {
      return qcore::result<std::string>::err(settings_error(
          errors::kStorageIoFailed,
          "settings file exceeds maximum allowed size"));
    }
    text.append(chunk.data(), static_cast<std::size_t>(bytes_read));
  }
  return qcore::result<std::string>::ok(std::move(text));
#else
  const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    const int err = errno;
    if (err == ELOOP) {
      return qcore::result<std::string>::err(qcore::error{
          qcore::security::errors::kSecurityReparsePointRejected,
          "settings file is a symlink", kCategory});
    }
    return qcore::result<std::string>::err(settings_error(
        errors::kStorageIoFailed,
        std::string("cannot open settings file: ") + std::strerror(err)));
  }
  struct stat st {};
  if (::fstat(fd, &st) != 0) {
    const int err = errno;
    (void)::close(fd);
    return qcore::result<std::string>::err(settings_error(
        errors::kStorageIoFailed,
        std::string("cannot stat settings file: ") + std::strerror(err)));
  }
  if (!S_ISREG(st.st_mode)) {
    (void)::close(fd);
    return qcore::result<std::string>::err(settings_error(
        errors::kStorageIoFailed, "settings path is not a regular file"));
  }
  if (st.st_size < 0 ||
      static_cast<std::uint64_t>(st.st_size) > kMaxSettingsBytes) {
    (void)::close(fd);
    return qcore::result<std::string>::err(settings_error(
        errors::kStorageIoFailed,
        "settings file exceeds maximum allowed size"));
  }
  const std::filesystem::path parent = path.parent_path();
  if (!parent.empty()) {
    std::error_code parent_ec;
    const auto canon_parent = std::filesystem::canonical(parent, parent_ec);
    if (parent_ec) {
      (void)::close(fd);
      return qcore::result<std::string>::err(settings_error(
          errors::kStorageIoFailed,
          "cannot stat settings parent directory: " + parent_ec.message()));
    }
    std::error_code file_ec;
    const auto canon_file = std::filesystem::canonical(path, file_ec);
    if (file_ec ||
        !qcore::security::is_path_within({canon_parent, canon_file})) {
      (void)::close(fd);
      return qcore::result<std::string>::err(qcore::error{
          qcore::security::errors::kSecurityPathOutsideRoot,
          "settings file escaped parent directory", kCategory});
    }
  }
  std::string text;
  text.reserve(static_cast<std::size_t>(st.st_size));
  std::vector<char> chunk(16384);  // heap: 16 KiB on the stack trips C6262 under /analyze
  while (true) {
    const ssize_t n = ::read(fd, chunk.data(), chunk.size());
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      const int err = errno;
      (void)::close(fd);
      return qcore::result<std::string>::err(settings_error(
          errors::kStorageIoFailed,
          std::string("settings read failed: ") + std::strerror(err)));
    }
    if (n == 0) {
      break;
    }
    if (text.size() + static_cast<std::size_t>(n) > kMaxSettingsBytes) {
      (void)::close(fd);
      return qcore::result<std::string>::err(settings_error(
          errors::kStorageIoFailed,
          "settings file exceeds maximum allowed size"));
    }
    text.append(chunk.data(), static_cast<std::size_t>(n));
  }
  (void)::close(fd);
  return qcore::result<std::string>::ok(std::move(text));
#endif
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
    if (!version_field->is_number()) {
      return qcore::result<loaded_document>::err(settings_error(
          errors::kStorageSettingsInvalid,
          "schema_version is not an integer"));
    }
    const double raw_version = version_field->as_number();
    if (!std::isfinite(raw_version) || std::trunc(raw_version) != raw_version ||
        raw_version < 1.0 ||
        raw_version > static_cast<double>(std::numeric_limits<int>::max())) {
      return qcore::result<loaded_document>::err(settings_error(
          errors::kStorageSettingsInvalid,
          "schema_version is out of valid positive integer range"));
    }
    version = static_cast<int>(raw_version);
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
  if (supported_schema < 1) {
    return qcore::result<settings_store>::err(settings_error(
        qcore::errors::kInvalidArgument,
        "supported_schema must be positive"));
  }
  std::error_code ec;
  const auto status = std::filesystem::symlink_status(path, ec);
  if (ec) {
    if (ec == std::errc::no_such_file_or_directory) {
      return qcore::result<settings_store>::ok(settings_store(
          path, supported_schema, qcore::json::value::object_type{}, false));
    }
    return qcore::result<settings_store>::err(settings_error(
        errors::kStorageIoFailed,
        "cannot stat settings file: " + ec.message()));
  }
  if (!std::filesystem::exists(status)) {
    return qcore::result<settings_store>::ok(settings_store(
        path, supported_schema, qcore::json::value::object_type{}, false));
  }
  if (std::filesystem::is_symlink(status)) {
    return qcore::result<settings_store>::err(qcore::error{
        qcore::security::errors::kSecurityReparsePointRejected,
        "settings file is a symlink or reparse point", kCategory});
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
  // Corrupt main file: fall back to the backup (also no-reparse).
  const std::filesystem::path bak = backup_path(path);
  std::error_code bak_ec;
  const auto bak_status = std::filesystem::symlink_status(bak, bak_ec);
  if (bak_ec || !std::filesystem::exists(bak_status)) {
    return qcore::result<settings_store>::err(doc.error());
  }
  if (std::filesystem::is_symlink(bak_status)) {
    return qcore::result<settings_store>::err(qcore::error{
        qcore::security::errors::kSecurityReparsePointRejected,
        "settings backup file is a symlink or reparse point", kCategory});
  }
  auto bak_text = read_text_file(bak);
  if (!bak_text.has_value()) {
    if (bak_text.error().code ==
            qcore::security::errors::kSecurityReparsePointRejected ||
        bak_text.error().code ==
            qcore::security::errors::kSecurityPathOutsideRoot) {
      return qcore::result<settings_store>::err(bak_text.error());
    }
    return qcore::result<settings_store>::err(doc.error());
  }
  auto bak_doc = parse_document(bak_text.value(), supported_schema);
  if (!bak_doc.has_value()) {
    if (bak_doc.error().code == errors::kStorageSchemaTooNew) {
      return qcore::result<settings_store>::err(bak_doc.error());
    }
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

qcore::result<void> settings_store::set_string(const std::string& key,
                                               std::string value) {
  auto valid = validate_key(key);
  if (!valid.has_value()) {
    return valid;
  }
  set_value(key, qcore::json::value::string(std::move(value)));
  return qcore::result<void>::ok();
}

qcore::result<void> settings_store::set_bool(const std::string& key,
                                             bool value) {
  auto valid = validate_key(key);
  if (!valid.has_value()) {
    return valid;
  }
  set_value(key, qcore::json::value::boolean(value));
  return qcore::result<void>::ok();
}

qcore::result<void> settings_store::set_number(const std::string& key,
                                               double value) {
  auto valid = validate_key(key);
  if (!valid.has_value()) {
    return valid;
  }
  if (!std::isfinite(value)) {
    return qcore::result<void>::err(
        settings_error(qcore::errors::kInvalidArgument,
                       "settings number value must be finite"));
  }
  set_value(key, qcore::json::value::number(value));
  return qcore::result<void>::ok();
}

qcore::result<void> settings_store::set_integer(const std::string& key,
                                                std::int64_t value) {
  auto valid = validate_key(key);
  if (!valid.has_value()) {
    return valid;
  }
  if (value > kMaxExactJsonInteger || value < -kMaxExactJsonInteger) {
    return qcore::result<void>::err(
        settings_error(qcore::errors::kInvalidArgument,
                       "settings integer exceeds exact JSON range"));
  }
  set_value(key, qcore::json::value::integer(value));
  return qcore::result<void>::ok();
}

qcore::result<void> settings_store::set_secret(
    const std::string& key, const qcore::security::secret_buffer& secret) {
  auto valid = validate_key(key);
  if (!valid.has_value()) {
    return valid;
  }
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
  const std::string text =
      qcore::json::value::object(std::move(out)).to_string();

  // Preserve the current good file as .bak before replacing it (STO-09),
  // rejecting symlinks and refusing to overwrite a newer-schema file.
  // Accepted risk (THREAT_MODEL.md §5): the read path is protected by
  // O_NOFOLLOW / no-reparse and containment, but symlink_status(),
  // read_text_file(), and the final write_file_atomic() are separate in
  // time. A same-user attacker (A2) who can swap the path in that window
  // already owns the data directory; this TOCTOU window is accepted under
  // the single-user threat model rather than eliminated.
  std::error_code ec;
  const auto status = std::filesystem::symlink_status(path_, ec);
  if (!ec && std::filesystem::is_symlink(status)) {
    return qcore::result<void>::err(qcore::error{
        qcore::security::errors::kSecurityReparsePointRejected,
        "settings file is a symlink or reparse point", kCategory});
  }
  if (!ec && std::filesystem::exists(status)) {
    auto current = read_text_file(path_);
    if (!current.has_value()) {
      return qcore::result<void>::err(current.error());
    }
    auto parsed = parse_document(current.value(), schema_version_);
    if (parsed.has_value()) {
      auto backed_up = write_file_atomic(
          backup_path(path_),
          {reinterpret_cast<const std::uint8_t*>(current.value().data()),
           current.value().size()});
      if (!backed_up.has_value()) {
        return backed_up;
      }
    } else if (parsed.error().code == errors::kStorageSchemaTooNew) {
      return qcore::result<void>::err(parsed.error());
    }
  }
  return write_file_atomic(
      path_, {reinterpret_cast<const std::uint8_t*>(text.data()),
              text.size()});
}

}  // namespace qcore::storage
