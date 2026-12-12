#include "qcore/host/activation.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <thread>
#include <utility>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/json/json.hpp"
#include "qcore/logging.hpp"
#include "qcore/path_text.hpp"
#include "qcore/storage/atomic_file.hpp"

#if defined(_WIN32)
#include "detail/webview2_include.hpp"
#include "qcore/ipc/transport.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/process_hardening.hpp"
#else
#include <random>
#include <unistd.h>
#endif

namespace qcore::host {
namespace {

constexpr const char* kLogSource = "qcore.host.activation";
constexpr std::string_view kRecordPrefix = "qact-";
constexpr std::string_view kRecordSuffix = ".qrec";
constexpr std::size_t kNonceHexLength = 32;

// Wraps an error so `return err(make_error(...))` converts to whichever
// result<T> the enclosing function returns.
struct activation_err {
  error value;
  template <typename T>
  [[nodiscard]] operator result<T>() const {
    return result<T>::err(value);
  }
};

[[nodiscard]] activation_err err(error value) {
  return {std::move(value)};
}

[[nodiscard]] bool is_digit(char ch) noexcept {
  return ch >= '0' && ch <= '9';
}

[[nodiscard]] bool is_lower_hex(char ch) noexcept {
  return is_digit(ch) || (ch >= 'a' && ch <= 'f');
}

struct civil_date {
  std::int64_t year;
  std::int64_t month;
  std::int64_t day;
};

[[nodiscard]] int days_in_month(civil_date date) noexcept {
  static constexpr std::array<int, 12> kDays = {31, 28, 31, 30, 31, 30,
                                                31, 31, 30, 31, 30, 31};
  if (date.month == 2) {
    const bool leap = (date.year % 4 == 0) &&
                      (date.year % 100 != 0 || date.year % 400 == 0);
    return leap ? 29 : 28;
  }
  return kDays[static_cast<std::size_t>(date.month - 1)];
}

// Howard Hinnant's civil-date algorithms: days since 1970-01-01.
[[nodiscard]] std::int64_t days_from_civil(civil_date date) noexcept {
  std::int64_t year = date.year;
  const std::int64_t month = date.month;
  const std::int64_t day = date.day;
  year -= month <= 2 ? 1 : 0;
  const std::int64_t era = (year >= 0 ? year : year - 399) / 400;
  const std::int64_t year_of_era = year - era * 400;
  const std::int64_t day_of_year =
      (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
  const std::int64_t day_of_era =
      year_of_era * 365 + year_of_era / 4 - year_of_era / 100 + day_of_year;
  return era * 146097 + day_of_era - 719468;
}

[[nodiscard]] civil_date civil_from_days(std::int64_t days) noexcept {
  days += 719468;
  const std::int64_t era = (days >= 0 ? days : days - 146096) / 146097;
  const std::int64_t day_of_era = days - era * 146097;
  const std::int64_t year_of_era =
      (day_of_era - day_of_era / 1460 + day_of_era / 36524 -
       day_of_era / 146096) /
      365;
  std::int64_t year = year_of_era + era * 400;
  const std::int64_t day_of_year =
      day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
  const std::int64_t month_prime = (5 * day_of_year + 2) / 153;
  const std::int64_t day = day_of_year - (153 * month_prime + 2) / 5 + 1;
  const std::int64_t month = month_prime + (month_prime < 10 ? 3 : -9);
  year += month <= 2 ? 1 : 0;
  return {year, month, day};
}

struct digit_field {
  std::size_t offset;
  std::size_t count;
};

[[nodiscard]] std::optional<std::int64_t> digits_value(
    std::string_view text, digit_field field) noexcept {
  std::int64_t value = 0;
  for (std::size_t i = 0; i < field.count; ++i) {
    const char ch = text[field.offset + i];
    if (!is_digit(ch)) {
      return std::nullopt;
    }
    value = value * 10 + (ch - '0');
  }
  return value;
}

[[nodiscard]] bool has_control_characters(std::string_view text) noexcept {
  for (const char ch : text) {
    const auto byte = static_cast<unsigned char>(ch);
    if (byte < 0x20 || byte == 0x7F) {
      return true;
    }
  }
  return false;
}

[[nodiscard]] std::string file_name_utf8(const std::filesystem::path& path) {
  const std::u8string name = path.filename().u8string();
  std::string out;
  out.reserve(name.size());
  for (const char8_t ch : name) {
    out.push_back(static_cast<char>(ch));
  }
  return out;
}

[[nodiscard]] bool is_sweep_candidate_name(std::string_view name) noexcept {
  return name.size() > kRecordPrefix.size() + kRecordSuffix.size() &&
         name.starts_with(kRecordPrefix) && name.ends_with(kRecordSuffix);
}

[[nodiscard]] std::string hex_encode(
    const std::array<std::uint8_t, 16>& bytes) {
  static constexpr std::array<char, 16> kHex = {'0', '1', '2', '3', '4', '5',
                                                '6', '7', '8', '9', 'a', 'b',
                                                'c', 'd', 'e', 'f'};
  std::string out;
  out.reserve(kNonceHexLength);
  for (const std::uint8_t byte : bytes) {
    out.push_back(kHex[byte >> 4]);
    out.push_back(kHex[byte & 0x0F]);
  }
  return out;
}

[[nodiscard]] std::string current_pid_string() {
#if defined(_WIN32)
  return std::to_string(static_cast<unsigned long>(::GetCurrentProcessId()));
#else
  return std::to_string(static_cast<long long>(::getpid()));
#endif
}

void log_rejected_record(std::string_view file_name, int error_code,
                         std::string_view detail) {
  // File name only: the claimed path inside a rejected record is never
  // logged, so a hostile record cannot write attacker-chosen text (or a
  // misleading path) into the host log. `detail` is the reading code's own
  // message ("cannot open activation record (sharing violation)"), never text
  // taken from the record, which is why the read path may pass it and the
  // validation paths do not.
  std::string message = "activation record rejected: ";
  message.append(file_name);
  message += " (error ";
  message += std::to_string(error_code);
  if (!detail.empty()) {
    message += ", ";
    message.append(detail);
  }
  message += ')';
  logging::logger::instance().warning(message, kLogSource);
}

void log_rejected_record(std::string_view file_name, int error_code) {
  log_rejected_record(file_name, error_code, std::string_view{});
}

}  // namespace

bool is_valid_doc_type(std::string_view doc_type) noexcept {
  if (doc_type.empty() || doc_type.size() > 96) {
    return false;
  }
  std::size_t segments = 0;
  std::size_t begin = 0;
  while (begin <= doc_type.size()) {
    const std::size_t dot = doc_type.find('.', begin);
    const std::size_t end =
        dot == std::string_view::npos ? doc_type.size() : dot;
    const std::string_view segment = doc_type.substr(begin, end - begin);
    if (segment.empty() || segment.front() == '-' ||
        segment.back() == '-') {
      return false;
    }
    for (const char ch : segment) {
      const bool ok = (ch >= 'a' && ch <= 'z') || is_digit(ch) || ch == '-';
      if (!ok) {
        return false;
      }
    }
    ++segments;
    if (dot == std::string_view::npos) {
      break;
    }
    begin = dot + 1;
  }
  return segments >= 3 && segments <= 6;
}

bool is_valid_nonce(std::string_view nonce) noexcept {
  if (nonce.size() != kNonceHexLength) {
    return false;
  }
  return std::all_of(nonce.begin(), nonce.end(),
                     [](char ch) { return is_lower_hex(ch); });
}

std::optional<std::chrono::system_clock::time_point> parse_iso8601_utc(
    std::string_view text) noexcept {
  std::size_t fraction_digits = 0;
  if (text.size() == 20) {
    if (text.back() != 'Z') {
      return std::nullopt;
    }
  } else if (text.size() >= 22 && text.size() <= 24) {
    if (text[19] != '.' || text.back() != 'Z') {
      return std::nullopt;
    }
    fraction_digits = text.size() - 21;
  } else {
    return std::nullopt;
  }
  if (text[4] != '-' || text[7] != '-' || text[10] != 'T' ||
      text[13] != ':' || text[16] != ':') {
    return std::nullopt;
  }
  const auto year = digits_value(text, {0, 4});
  const auto month = digits_value(text, {5, 2});
  const auto day = digits_value(text, {8, 2});
  const auto hour = digits_value(text, {11, 2});
  const auto minute = digits_value(text, {14, 2});
  const auto second = digits_value(text, {17, 2});
  if (!year.has_value() || !month.has_value() || !day.has_value() ||
      !hour.has_value() || !minute.has_value() || !second.has_value()) {
    return std::nullopt;
  }
  if (*month < 1 || *month > 12 || *day < 1 ||
      *day > days_in_month({*year, *month, *day}) || *hour > 23 || *minute > 59 ||
      *second > 59) {
    return std::nullopt;
  }
  std::int64_t fraction_ms = 0;
  if (fraction_digits > 0) {
    const auto fraction = digits_value(text, {20, fraction_digits});
    if (!fraction.has_value()) {
      return std::nullopt;
    }
    fraction_ms = *fraction;
    for (std::size_t i = fraction_digits; i < 3; ++i) {
      fraction_ms *= 10;
    }
  }
  const std::int64_t epoch_seconds =
      days_from_civil({*year, *month, *day}) * 86400 + *hour * 3600 +
      *minute * 60 + *second;
  return std::chrono::system_clock::time_point{
             std::chrono::seconds{epoch_seconds}} +
         std::chrono::milliseconds{fraction_ms};
}

std::string format_iso8601_utc(
    std::chrono::system_clock::time_point when) {
  const std::int64_t total_seconds =
      std::chrono::duration_cast<std::chrono::seconds>(
          when.time_since_epoch())
          .count();
  std::int64_t days = total_seconds / 86400;
  std::int64_t remainder = total_seconds % 86400;
  if (remainder < 0) {
    remainder += 86400;
    days -= 1;
  }
  const civil_date date = civil_from_days(days);
  const std::int64_t hour = remainder / 3600;
  const std::int64_t minute = (remainder % 3600) / 60;
  const std::int64_t second = remainder % 60;
  std::array<char, 32> buffer{};
  const int written = std::snprintf(
      buffer.data(), buffer.size(), "%04d-%02d-%02dT%02d:%02d:%02dZ",
      static_cast<int>(date.year), static_cast<int>(date.month),
      static_cast<int>(date.day), static_cast<int>(hour),
      static_cast<int>(minute), static_cast<int>(second));
  if (written < 0) {
    return {};
  }
  return {buffer.data(), static_cast<std::size_t>(written)};
}

result<void> validate_activation_request(
    const activation_request& request,
    std::chrono::system_clock::time_point now) {
  if (request.schema_version != kActivationSchemaVersion) {
    return err(make_error(kActivationUnsupportedVersion,
                      "unsupported activation schema_version", "host"));
  }
  if (request.action != "open") {
    return err(make_error(kActivationBadRecord, "unsupported activation action",
                      "host"));
  }
  if (request.path.empty() ||
      !qcore::is_absolute_path_utf8(request.path)) {
    return err(make_error(kActivationBadPath,
                      "activation path is empty or not absolute", "host"));
  }
  if (has_control_characters(request.path)) {
    return err(make_error(kActivationBadPath,
                      "activation path contains control characters", "host"));
  }
  if (!request.doc_type.empty() && !is_valid_doc_type(request.doc_type)) {
    return err(make_error(kActivationBadRecord, "invalid activation doc_type",
                      "host"));
  }
  if (request.origin != "shell" && request.origin != "protocol" &&
      request.origin != "internal") {
    return err(make_error(kActivationBadOrigin, "unknown activation origin",
                      "host"));
  }
  const bool pid_ok =
      !request.requesting_pid.empty() &&
      std::all_of(request.requesting_pid.begin(),
                  request.requesting_pid.end(),
                  [](char ch) { return is_digit(ch); });
  if (!pid_ok) {
    return err(make_error(kActivationBadRecord,
                      "activation requesting_pid is not decimal", "host"));
  }
  const auto requested = parse_iso8601_utc(request.requested_utc);
  if (!requested.has_value()) {
    return err(make_error(kActivationBadRecord,
                      "activation requested_utc is not ISO-8601 UTC", "host"));
  }
  if (*requested > now) {
    return err(make_error(kActivationBadRecord,
                      "activation requested_utc is in the future", "host"));
  }
  if (now - *requested > kActivationMaxAge) {
    return err(make_error(kActivationTooOld, "activation record is too old",
                      "host"));
  }
  if (!is_valid_nonce(request.nonce)) {
    return err(make_error(kActivationBadNonce, "invalid activation nonce",
                      "host"));
  }
  return result<void>::ok();
}

result<std::string> serialize_activation_request(
    const activation_request& request) {
  json::value::object_type fields;
  fields.emplace_back("schema_version",
                      json::value::integer(request.schema_version));
  fields.emplace_back("action", json::value::string(request.action));
  fields.emplace_back("path", json::value::string(request.path));
  fields.emplace_back("doc_type", json::value::string(request.doc_type));
  fields.emplace_back("origin", json::value::string(request.origin));
  fields.emplace_back("requesting_pid",
                      json::value::string(request.requesting_pid));
  fields.emplace_back("requested_utc",
                      json::value::string(request.requested_utc));
  fields.emplace_back("nonce", json::value::string(request.nonce));
  std::string text = json::value::object(std::move(fields)).to_string();
  if (text.size() > kActivationMaxRecordBytes) {
    return err(make_error(kActivationRecordTooLarge,
                      "activation record exceeds the 4 KiB cap", "host"));
  }
  return result<std::string>::ok(std::move(text));
}

result<activation_request> parse_activation_record(
    std::string_view bytes, std::chrono::system_clock::time_point now) {
  if (bytes.size() > kActivationMaxRecordBytes) {
    return err(make_error(kActivationRecordTooLarge,
                      "activation record exceeds the 4 KiB cap", "host"));
  }
  if (bytes.empty()) {
    return err(make_error(kActivationBadRecord, "activation record is empty",
                      "host"));
  }
  auto parsed = json::parse(std::string{bytes});
  if (!parsed.has_value() || !parsed.value().is_object()) {
    return err(make_error(kActivationBadRecord,
                      "activation record is not a JSON object", "host"));
  }
  const json::value& root = parsed.value();
  const json::value* version = root.find("schema_version");
  if (version == nullptr || !version->is_number()) {
    return err(make_error(kActivationBadRecord,
                      "activation record has no numeric schema_version",
                      "host"));
  }
  const double version_number = version->as_number();
  if (std::floor(version_number) != version_number) {
    return err(make_error(kActivationBadRecord,
                      "activation schema_version is not an integer", "host"));
  }
  if (version_number != static_cast<double>(kActivationSchemaVersion)) {
    return err(make_error(kActivationUnsupportedVersion,
                      "unsupported activation schema_version", "host"));
  }
  if (root.as_object().size() != 8) {
    return err(make_error(kActivationBadRecord,
                      "activation record does not carry exactly the v1 fields",
                      "host"));
  }
  activation_request request;
  request.schema_version = kActivationSchemaVersion;
  const auto take_string = [&root](std::string_view key,
                                   std::string& out) -> bool {
    const json::value* field = root.find(key);
    if (field == nullptr || !field->is_string()) {
      return false;
    }
    out = field->as_string();
    return true;
  };
  if (!take_string("action", request.action) ||
      !take_string("path", request.path) ||
      !take_string("doc_type", request.doc_type) ||
      !take_string("origin", request.origin) ||
      !take_string("requesting_pid", request.requesting_pid) ||
      !take_string("requested_utc", request.requested_utc) ||
      !take_string("nonce", request.nonce)) {
    return err(make_error(kActivationBadRecord,
                      "activation record is missing a string field", "host"));
  }
  if (auto valid = validate_activation_request(request, now);
      !valid.has_value()) {
    return err(valid.error());
  }
  return result<activation_request>::ok(std::move(request));
}

std::string activation_record_file_name(std::string_view nonce) {
  std::string name{kRecordPrefix};
  name.append(nonce);
  name.append(kRecordSuffix);
  return name;
}

bool is_activation_record_file_name(std::string_view name) noexcept {
  const std::size_t expected =
      kRecordPrefix.size() + kNonceHexLength + kRecordSuffix.size();
  if (name.size() != expected || !name.starts_with(kRecordPrefix) ||
      !name.ends_with(kRecordSuffix)) {
    return false;
  }
  return is_valid_nonce(
      name.substr(kRecordPrefix.size(), kNonceHexLength));
}

namespace {

// Reads one record file's bytes, enforcing the size cap before reading
// the body. A symlink (or, on Windows, any reparse point) is rejected
// as a bad record: a record must be a plain file the writer created,
// never a link to somewhere else.
[[nodiscard]] result<std::string> read_record_file(
    const std::filesystem::path& path) {
  std::error_code ec;
  const std::filesystem::file_status status =
      std::filesystem::symlink_status(path, ec);
  if (ec) {
    return err(make_error(errors::kIoError, "cannot stat activation record",
                      "host"));
  }
  if (status.type() == std::filesystem::file_type::symlink ||
      !std::filesystem::is_regular_file(status)) {
    return err(make_error(kActivationBadRecord,
                      "activation record is not a regular file", "host"));
  }
  const std::uintmax_t size = std::filesystem::file_size(path, ec);
  if (ec) {
    return err(make_error(errors::kIoError, "cannot size activation record",
                      "host"));
  }
  if (size > kActivationMaxRecordBytes) {
    return err(make_error(kActivationRecordTooLarge,
                      "activation record exceeds the 4 KiB cap", "host"));
  }
#if defined(_WIN32)
  auto handle = security::open_file_no_reparse(path);
  if (!handle.has_value()) {
    if (handle.error().code == security::errors::kSecurityReparsePointRejected) {
      return err(make_error(kActivationBadRecord,
                        "activation record is a reparse point", "host"));
    }
    return err(handle.error());
  }
  const HANDLE native = static_cast<HANDLE>(handle.value().native_handle());
  std::string bytes;
  bytes.resize(static_cast<std::size_t>(size));
  std::size_t offset = 0;
  while (offset < bytes.size()) {
    DWORD chunk = 0;
    const DWORD want = static_cast<DWORD>(bytes.size() - offset);
    if (::ReadFile(native, bytes.data() + offset, want, &chunk, nullptr) ==
        FALSE) {
      return err(make_error(errors::kIoError, "cannot read activation record",
                        "host"));
    }
    if (chunk == 0) {
      break;
    }
    offset += chunk;
  }
  bytes.resize(offset);
  return result<std::string>::ok(std::move(bytes));
#else
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return err(make_error(errors::kIoError, "cannot open activation record",
                      "host"));
  }
  std::string bytes{std::istreambuf_iterator<char>(in),
                    std::istreambuf_iterator<char>()};
  if (in.bad()) {
    return err(make_error(errors::kIoError, "cannot read activation record",
                      "host"));
  }
  return result<std::string>::ok(std::move(bytes));
#endif
}

[[nodiscard]] result<std::vector<std::filesystem::path>>
list_record_candidates(const std::filesystem::path& root) {
  std::vector<std::filesystem::path> candidates;
  std::error_code ec;
  if (!std::filesystem::exists(root, ec)) {
    return result<std::vector<std::filesystem::path>>::ok(std::move(candidates));
  }
  std::filesystem::directory_iterator it(root, ec);
  if (ec) {
    return err(make_error(errors::kIoError, "cannot list activation root",
                      "host"));
  }
  for (const auto& entry : it) {
    if (is_activation_record_file_name(file_name_utf8(entry.path()))) {
      candidates.push_back(entry.path());
    }
  }
  std::sort(candidates.begin(), candidates.end(),
            [](const std::filesystem::path& lhs,
               const std::filesystem::path& rhs) {
              return file_name_utf8(lhs) < file_name_utf8(rhs);
            });
  return result<std::vector<std::filesystem::path>>::ok(std::move(candidates));
}

// The requested_utc a sweep can read from a record file, when the file
// is a regular file within the cap and its JSON carries a parseable
// timestamp. Anything else yields nullopt and the sweep falls back to
// the file's modification time.
[[nodiscard]] std::optional<std::chrono::system_clock::time_point>
sweep_timestamp(const std::filesystem::path& path) {
  std::error_code ec;
  const std::filesystem::file_status status =
      std::filesystem::symlink_status(path, ec);
  if (ec || !std::filesystem::is_regular_file(status)) {
    return std::nullopt;
  }
  const std::uintmax_t size = std::filesystem::file_size(path, ec);
  if (ec || size > kActivationMaxRecordBytes) {
    return std::nullopt;
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return std::nullopt;
  }
  const std::string bytes{std::istreambuf_iterator<char>(in),
                          std::istreambuf_iterator<char>()};
  auto parsed = json::parse(bytes);
  if (!parsed.has_value() || !parsed.value().is_object()) {
    return std::nullopt;
  }
  const json::value* field = parsed.value().find("requested_utc");
  if (field == nullptr || !field->is_string()) {
    return std::nullopt;
  }
  return parse_iso8601_utc(field->as_string());
}

}  // namespace

result<std::filesystem::path> write_activation_record(
    const std::filesystem::path& root, const activation_request& request) {
  if (!is_valid_nonce(request.nonce)) {
    return err(make_error(kActivationBadNonce, "invalid activation nonce",
                      "host"));
  }
  auto text = serialize_activation_request(request);
  if (!text.has_value()) {
    return err(text.error());
  }
  const std::string name = activation_record_file_name(request.nonce);
  const std::filesystem::path final_path = root / name;
  const std::filesystem::path temp_path =
      root / (name + ".qtmp-" + request.nonce);
  const std::vector<std::uint8_t> bytes(text.value().begin(),
                                        text.value().end());
  if (auto written = storage::write_file_atomic(temp_path, bytes);
      !written.has_value()) {
    return err(written.error());
  }
  std::error_code ec;
  std::filesystem::rename(temp_path, final_path, ec);
  if (ec) {
    std::error_code cleanup_ec;
    std::filesystem::remove(temp_path, cleanup_ec);
    return err(make_error(errors::kIoError,
                      "cannot publish activation record", "host"));
  }
  return result<std::filesystem::path>::ok(final_path);
}

result<std::optional<activation_request>> take_record(
    const std::filesystem::path& root,
    std::chrono::system_clock::time_point now) {
  auto candidates = list_record_candidates(root);
  if (!candidates.has_value()) {
    return err(candidates.error());
  }
  if (candidates.value().empty()) {
    return result<std::optional<activation_request>>::ok(std::nullopt);
  }
  const std::filesystem::path path = candidates.value().front();
  const std::string name = file_name_utf8(path);
  auto bytes = read_record_file(path);
  if (!bytes.has_value()) {
    // The reading code's message goes into the log beside the code, so the
    // next occurrence names its site instead of saying "error 3".
    log_rejected_record(name, bytes.error().code, bytes.error().message);
    // Two kinds of failure arrive here, and they need opposite treatment.
    // kIoError means the bytes could not be read at all - another process
    // holding the file open for a moment, a virus scanner reading a file it
    // has just seen created, a backup agent. That is usually transient, and
    // this code used to delete the record before the read was checked, which
    // turned a moment of contention into a lost open request with nothing but
    // a warning to show for it: the run that produced this comment lost a
    // document.open that way. Such a record is left where it is and the next
    // poll tick (200 ms) tries again; sweep_activation_dir still deletes
    // anything older than kActivationMaxAge, so a permanently unreadable
    // record is swept rather than retried forever.
    if (bytes.error().code == errors::kIoError) {
      return err(bytes.error());
    }
    // Anything else means the record was rejected on its contents - it is not
    // a regular file, it is larger than kActivationMaxRecordBytes, it is a
    // reparse point. Those are properties of the file, not of the moment, so
    // the next tick would reject it identically; it is deleted here, as it was
    // before, rather than left to be re-read until the age sweep collects it.
    std::error_code remove_ec;
    std::filesystem::remove(path, remove_ec);
    return err(bytes.error());
  }
  // A record that WAS read is deleted before anything is returned, valid or
  // not, so it can never be consumed twice.
  std::error_code ec;
  const bool removed = std::filesystem::remove(path, ec);
  if (!removed) {
    std::error_code exists_ec;
    if (std::filesystem::exists(path, exists_ec)) {
      return err(make_error(errors::kIoError,
                        "cannot delete consumed activation record", "host"));
    }
    // Another consumer took it first; there is nothing for us to open.
    return result<std::optional<activation_request>>::ok(std::nullopt);
  }
  auto request = parse_activation_record(bytes.value(), now);
  if (!request.has_value()) {
    log_rejected_record(name, request.error().code);
    return err(request.error());
  }
  const std::string_view file_nonce{
      name.data() + kRecordPrefix.size(), kNonceHexLength};
  if (request.value().nonce != file_nonce) {
    log_rejected_record(name, kActivationBadNonce);
    return err(make_error(kActivationBadNonce,
                      "activation nonce does not match its file name",
                      "host"));
  }
  return result<std::optional<activation_request>>::ok(std::move(request).take_value());
}

result<std::optional<activation_request>> take_record(
    const std::filesystem::path& root) {
  return take_record(root, std::chrono::system_clock::now());
}

result<std::size_t> sweep_activation_dir(
    const std::filesystem::path& root,
    std::chrono::system_clock::time_point now) {
  std::error_code ec;
  if (!std::filesystem::exists(root, ec)) {
    return result<std::size_t>::ok(std::size_t{0});
  }
  std::filesystem::directory_iterator it(root, ec);
  if (ec) {
    return err(make_error(errors::kIoError, "cannot list activation root",
                      "host"));
  }
  std::size_t deleted = 0;
  for (const auto& entry : it) {
    const std::string name = file_name_utf8(entry.path());
    if (!is_sweep_candidate_name(name)) {
      continue;
    }
    std::error_code status_ec;
    const std::filesystem::file_status status =
        std::filesystem::symlink_status(entry.path(), status_ec);
    if (status_ec || std::filesystem::is_directory(status)) {
      continue;
    }
    bool stale = false;
    if (const auto requested = sweep_timestamp(entry.path());
        requested.has_value()) {
      stale = now - *requested > kActivationMaxAge;
    } else {
      // Unparseable files are aged by modification time, the robust
      // choice when the record itself cannot be trusted to say.
      std::error_code time_ec;
      const auto modified =
          std::filesystem::last_write_time(entry.path(), time_ec);
      if (!time_ec) {
        stale = std::filesystem::file_time_type::clock::now() - modified >
                kActivationMaxAge;
      }
    }
    if (!stale) {
      continue;
    }
    std::error_code remove_ec;
    if (std::filesystem::remove(entry.path(), remove_ec)) {
      ++deleted;
    }
  }
  std::string message = "activation sweep deleted ";
  message += std::to_string(deleted);
  message += " stale record(s)";
  logging::logger::instance().info(message, kLogSource);
  return result<std::size_t>::ok(deleted);
}

result<std::size_t> sweep_activation_dir(const std::filesystem::path& root) {
  return sweep_activation_dir(root, std::chrono::system_clock::now());
}

result<std::string> generate_activation_nonce() {
  std::array<std::uint8_t, 16> bytes{};
#if defined(_WIN32)
  ipc::cng_token_source source;
  auto token = source.next_token();
  if (!token.has_value()) {
    return err(token.error());
  }
  std::copy_n(token.value().begin(), bytes.size(), bytes.begin());
#else
  std::random_device device;
  for (std::size_t i = 0; i < bytes.size(); i += 4) {
    const std::uint32_t word = static_cast<std::uint32_t>(device());
    bytes[i] = static_cast<std::uint8_t>(word & 0xFFU);
    bytes[i + 1] = static_cast<std::uint8_t>((word >> 8) & 0xFFU);
    bytes[i + 2] = static_cast<std::uint8_t>((word >> 16) & 0xFFU);
    bytes[i + 3] = static_cast<std::uint8_t>((word >> 24) & 0xFFU);
  }
#endif
  return result<std::string>::ok(hex_encode(bytes));
}

result<void> deliver_activation(const std::filesystem::path& root,
                                const activation_request& request,
                                std::chrono::milliseconds wait) {
  activation_request completed = request;
  auto nonce = generate_activation_nonce();
  if (!nonce.has_value()) {
    return err(nonce.error());
  }
  completed.nonce = std::move(nonce).take_value();
  if (completed.requesting_pid.empty()) {
    completed.requesting_pid = current_pid_string();
  }
  const auto now = std::chrono::system_clock::now();
  if (completed.requested_utc.empty()) {
    completed.requested_utc = format_iso8601_utc(now);
  }
  if (auto valid = validate_activation_request(completed, now);
      !valid.has_value()) {
    return err(valid.error());
  }
  auto written = write_activation_record(root, completed);
  if (!written.has_value()) {
    return err(written.error());
  }
  const std::filesystem::path& record_path = written.value();
  const auto deadline = std::chrono::steady_clock::now() + wait;
  for (;;) {
    std::error_code ec;
    if (!std::filesystem::exists(record_path, ec)) {
      return result<void>::ok();
    }
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now());
    if (remaining <= std::chrono::milliseconds::zero()) {
      break;
    }
    std::this_thread::sleep_for(
        std::min(remaining, std::chrono::milliseconds{25}));
  }
  std::error_code ec;
  if (!std::filesystem::exists(record_path, ec)) {
    return result<void>::ok();
  }
  return err(make_error(kActivationDeliveryTimeout,
                    "activation record was not consumed in time", "host"));
}

result<void> deliver_activation(const std::filesystem::path& root,
                                const activation_request& request) {
  return deliver_activation(root, request, kActivationDefaultWait);
}

bool activation_dedupe::should_open(
    std::string_view path, std::chrono::system_clock::time_point now) {
  if (last_open_.has_value() && last_path_ == path &&
      now - *last_open_ < kActivationDedupeWindow) {
    return false;
  }
  last_path_ = std::string{path};
  last_open_ = now;
  return true;
}

void activation_dedupe::reset() noexcept {
  last_path_.clear();
  last_open_.reset();
}

qcore::json::value document_open_payload(const pending_document& doc) {
  return qcore::json::value::object({
      {"present", qcore::json::value::boolean(doc.present)},
      {"path", qcore::json::value::string(doc.path)},
      {"doc_type", qcore::json::value::string(doc.doc_type)},
      {"origin", qcore::json::value::string(doc.origin)},
      {"reason", qcore::json::value::string(doc.reason)},
  });
}

void pending_activation_state::set(const activation_request& request) {
  pending_document doc;
  doc.present = true;
  doc.path = request.path;
  doc.doc_type = request.doc_type;
  doc.origin = request.origin;
  doc.reason.clear();
  pending_ = std::move(doc);
}

void pending_activation_state::set(pending_document doc) {
  if (!doc.present) {
    pending_.reset();
    return;
  }
  pending_ = std::move(doc);
}

bool pending_activation_state::has_pending() const noexcept {
  return pending_.has_value();
}

pending_document pending_activation_state::get() const {
  return pending_.value_or(pending_document{});
}

bool pending_activation_state::ack() noexcept {
  if (!pending_.has_value()) {
    return false;
  }
  pending_.reset();
  return true;
}

result<bool> prepare_activation_root(
    const std::filesystem::path& activation_root) {
  if (activation_root.empty()) {
    return result<bool>::ok(false);
  }
#if defined(_WIN32)
  const result<void> secured =
      qcore::security::secure_data_directory(activation_root);
  if (!secured.has_value()) {
    return err(secured.error());
  }
  return result<bool>::ok(true);
#else
  std::error_code ec;
  const std::filesystem::file_status st =
      std::filesystem::symlink_status(activation_root, ec);
  if (!ec && std::filesystem::exists(st)) {
    if (std::filesystem::is_symlink(st)) {
      return err(make_error(
          errors::kIoError,
          "activation_root must not be a symbolic link", kLogSource));
    }
    if (!std::filesystem::is_directory(st)) {
      return err(make_error(
          errors::kIoError,
          "activation_root exists and is not a directory", kLogSource));
    }
  } else {
    ec.clear();
    std::filesystem::create_directories(activation_root, ec);
    if (ec) {
      return err(make_error(
          errors::kIoError,
          "failed to create activation_root directory: " + ec.message(),
          kLogSource));
    }
  }
  std::filesystem::permissions(
      activation_root, std::filesystem::perms::owner_all,
      std::filesystem::perm_options::replace, ec);
  if (ec) {
    return err(make_error(
        errors::kIoError,
        "failed to secure activation_root directory permissions: " +
            ec.message(),
        kLogSource));
  }
  return result<bool>::ok(true);
#endif
}

std::optional<activation_request> poll_activation_once(
    const std::filesystem::path& root, activation_dedupe& dedupe,
    std::chrono::system_clock::time_point now) {
  if (root.empty()) {
    return std::nullopt;
  }
  result<std::optional<activation_request>> taken = take_record(root, now);
  if (!taken.has_value()) {
    // Validation errors are already consumed and logged with the file name
    // only by take_record(). Directory I/O errors are non-fatal for a tick.
    return std::nullopt;
  }
  std::optional<activation_request> maybe_request = std::move(taken).take_value();
  if (!maybe_request.has_value()) {
    return std::nullopt;
  }
  activation_request request = std::move(*maybe_request);
  if (!dedupe.should_open(request.path, now)) {
    qcore::logging::logger::instance().info(
        "activation record suppressed inside dedupe window", kLogSource);
    return std::nullopt;
  }
  return request;
}

std::optional<activation_request> poll_activation_once(
    const std::filesystem::path& root, activation_dedupe& dedupe) {
  return poll_activation_once(root, dedupe, std::chrono::system_clock::now());
}

}  // namespace qcore::host
