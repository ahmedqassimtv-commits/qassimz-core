#include "qcore/config.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <system_error>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "qcore/path_text.hpp"
#include "qcore/resource.hpp"

namespace qcore {

namespace {

// Keys: non-empty, lowercase ascii letters / digits / underscore / dot.
bool is_valid_key(std::string_view key) {
  if (key.empty()) {
    return false;
  }
  for (const char c : key) {
    const bool ok = ((c >= 'a') && (c <= 'z')) || ((c >= '0') && (c <= '9')) ||
                    (c == '_') || (c == '.');
    if (!ok) {
      return false;
    }
  }
  return true;
}

std::string_view trim(std::string_view text) {
  const std::size_t first = text.find_first_not_of(" \t\r");
  if (first == std::string_view::npos) {
    return {};
  }
  const std::size_t last = text.find_last_not_of(" \t\r");
  return text.substr(first, last - first + 1);
}

std::string lowercase(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    if ((c >= 'A') && (c <= 'Z')) {
      out.push_back(static_cast<char>(c - 'A' + 'a'));
    } else {
      out.push_back(c);
    }
  }
  return out;
}

constexpr std::uintmax_t kMaxConfigFileBytes =
    std::uintmax_t{1024} * std::uintmax_t{1024};

}  // namespace

// Defined here (not = default): an explicitly-defaulted constructor would
// keep the implicit noexcept, so this user-provided definition is what
// actually removes it (see config.hpp).
config::config() {}

result<config> config::load_file(const std::filesystem::path& path) {
  std::error_code ec;
  if (!std::filesystem::is_regular_file(path, ec) || ec) {
    return result<config>::err(make_error(
        errors::kIoError,
        "cannot open config file: '" + path_to_utf8(path) + "'", "io"));
  }
  const std::uintmax_t size = std::filesystem::file_size(path, ec);
  if (ec || size > kMaxConfigFileBytes) {
    return result<config>::err(make_error(
        errors::kIoError,
        "config file exceeds size limit: '" + path_to_utf8(path) + "'", "io"));
  }
  std::ifstream file(path, std::ios::binary);
  if (!file.is_open()) {
    return result<config>::err(make_error(
        errors::kIoError,
        "cannot open config file: '" + path_to_utf8(path) + "'", "io"));
  }
  // Enforce the cap during the read itself, not only via the file_size
  // pre-check above: a file that grows between the size check and the
  // read must not be slurped unbounded. Read at most cap+1 bytes and
  // reject as soon as the cap is exceeded.
  std::string contents;
  contents.reserve(static_cast<std::size_t>(size));
  std::array<char, 8192> buffer{};
  while (file) {
    const std::size_t remaining =
        static_cast<std::size_t>(kMaxConfigFileBytes) + 1 - contents.size();
    const std::size_t chunk = std::min(buffer.size(), remaining);
    file.read(buffer.data(), static_cast<std::streamsize>(chunk));
    const std::size_t got = static_cast<std::size_t>(file.gcount());
    contents.append(buffer.data(), got);
    if (contents.size() > kMaxConfigFileBytes) {
      return result<config>::err(make_error(
          errors::kIoError,
          "config file exceeds size limit: '" + path_to_utf8(path) + "'",
          "io"));
    }
    if (got < chunk) {
      break;
    }
  }
  if (file.bad() || (file.fail() && !file.eof())) {
    return result<config>::err(make_error(
        errors::kIoError,
        "failed while reading config file: '" + path_to_utf8(path) + "'", "io"));
  }
  return from_string(contents);
}

result<config> config::from_string(std::string_view text) {
  config parsed;
  std::istringstream stream{std::string(text)};
  std::string line;
  std::size_t line_number = 0;
  while (std::getline(stream, line)) {
    ++line_number;
    const std::string_view trimmed = trim(line);
    if (trimmed.empty()) {
      continue;
    }
    if (trimmed.front() == '#') {
      continue;
    }
    const std::size_t equals = trimmed.find('=');
    if (equals == std::string_view::npos) {
      return result<config>::err(make_error(
          errors::kInvalidArgument,
          "config line " + std::to_string(line_number) +
              ": expected 'key = value'",
          "config"));
    }
    const std::string key(trim(trimmed.substr(0, equals)));
    const std::string value(trim(trimmed.substr(equals + 1)));
    if (!is_valid_key(key)) {
      return result<config>::err(make_error(
          errors::kInvalidArgument,
          "config line " + std::to_string(line_number) + ": invalid key '" +
              key + "'",
          "config"));
    }
    if (parsed.store_.find(key) != parsed.store_.end()) {
      return result<config>::err(make_error(
          errors::kInvalidArgument,
          "config line " + std::to_string(line_number) + ": duplicate key '" +
              key + "'",
          "config"));
    }
    parsed.store_.emplace(key, value);
  }
  return result<config>::ok(std::move(parsed));
}

result<std::string> config::get_string(std::string_view key) const {
  const auto it = store_.find(std::string(key));
  if (it == store_.end()) {
    return result<std::string>::err(make_error(
        errors::kNotFound,
        "config key not found: '" + std::string(key) + "'", "config"));
  }
  return result<std::string>::ok(it->second);
}

result<std::int64_t> config::get_int(std::string_view key) const {
  const result<std::string> raw = get_string(key);
  if (!raw.has_value()) {
    return result<std::int64_t>::err(raw.error());
  }
  const std::string& text = raw.value();
  std::int64_t value = 0;
  const char* const begin = text.data();
  const char* const end = begin + text.size();
  const std::from_chars_result parsed = std::from_chars(begin, end, value);
  if ((parsed.ec != std::errc()) || (parsed.ptr != end)) {
    return result<std::int64_t>::err(make_error(
        errors::kInvalidArgument,
        "config key '" + std::string(key) +
            "' is not a valid integer: '" + text + "'",
        "config"));
  }
  return result<std::int64_t>::ok(value);
}

result<bool> config::get_bool(std::string_view key) const {
  const result<std::string> raw = get_string(key);
  if (!raw.has_value()) {
    return result<bool>::err(raw.error());
  }
  const std::string& text = raw.value();
  if ((text == "true") || (text == "1")) {
    return result<bool>::ok(true);
  }
  if ((text == "false") || (text == "0")) {
    return result<bool>::ok(false);
  }
  return result<bool>::err(make_error(
      errors::kInvalidArgument,
      "config key '" + std::string(key) +
          "' is not a valid boolean (expected true/false/1/0): '" + text +
          "'",
      "config"));
}

result<double> config::get_double(std::string_view key) const {
  const result<std::string> raw = get_string(key);
  if (!raw.has_value()) {
    return result<double>::err(raw.error());
  }
  const std::string& text = raw.value();
  double value = 0.0;
  const char* const begin = text.data();
  const char* const end = begin + text.size();
  const std::from_chars_result parsed = std::from_chars(begin, end, value);
  if ((parsed.ec != std::errc()) || (parsed.ptr != end)) {
    return result<double>::err(make_error(
        errors::kInvalidArgument,
        "config key '" + std::string(key) +
            "' is not a valid number: '" + text + "'",
        "config"));
  }
  return result<double>::ok(value);
}

result<void> config::set(std::string_view key, std::string value) {
  if (!is_valid_key(key)) {
    return result<void>::err(make_error(
        errors::kInvalidArgument,
        "invalid config key: '" + std::string(key) + "'", "config"));
  }
  store_[std::string(key)] = std::move(value);
  return result<void>::ok();
}

result<void> config::set(std::string_view key, const char* value) {
  if (value == nullptr) {
    return result<void>::err(make_error(
        errors::kInvalidArgument,
        "null value for config key: '" + std::string(key) + "'", "config"));
  }
  return set(key, std::string(value));
}

result<void> config::set(std::string_view key, std::int64_t value) {
  return set(key, std::to_string(value));
}

result<void> config::set(std::string_view key, bool value) {
  return set(key, value ? std::string("true") : std::string("false"));
}

result<void> config::set(std::string_view key, double value) {
  char buffer[64];
  const std::to_chars_result converted =
      std::to_chars(buffer, buffer + sizeof(buffer), value);
  if (converted.ec != std::errc()) {
    return result<void>::err(make_error(
        errors::kInvalidArgument,
        "cannot format double for config key: '" + std::string(key) + "'",
        "config"));
  }
  return set(key, std::string(buffer, converted.ptr));
}

result<void> config::load_environment(std::string_view prefix) {
  // One environment entry ("NAME=value"): apply it when NAME starts with
  // the prefix, ignore it otherwise.
  const auto apply = [this, prefix](std::string_view item) -> result<void> {
    const std::size_t equals = item.find('=');
    if (equals == std::string_view::npos) {
      return result<void>::ok();
    }
    const std::string_view name = item.substr(0, equals);
    if (name.substr(0, prefix.size()) != prefix) {
      return result<void>::ok();
    }
    const std::string key = lowercase(name.substr(prefix.size()));
    if (!is_valid_key(key)) {
      return result<void>::err(make_error(
          errors::kInvalidArgument,
          "environment variable '" + std::string(name) +
              "' produces invalid config key '" + key + "'",
          "config"));
    }
    store_[key] = std::string(item.substr(equals + 1));
    return result<void>::ok();
  };

#ifdef _WIN32
  wchar_t* const block = ::GetEnvironmentStringsW();
  if (block == nullptr) {
    return result<void>::err(make_error(errors::kIoError,
                                         "failed to read the environment block",
                                         "config"));
  }
  const scope_exit free_block([block]() noexcept {
    static_cast<void>(::FreeEnvironmentStringsW(block));
  });
  for (wchar_t* entry = block; *entry != L'\0';) {
    const std::wstring_view wide_entry(entry);
    entry += wide_entry.size() + 1;
    if (wide_entry.empty()) {
      continue;
    }
    const int needed = ::WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, wide_entry.data(),
        static_cast<int>(wide_entry.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
      continue;
    }
    std::string utf8_entry(static_cast<std::size_t>(needed), '\0');
    const int written = ::WideCharToMultiByte(
        CP_UTF8, WC_ERR_INVALID_CHARS, wide_entry.data(),
        static_cast<int>(wide_entry.size()), utf8_entry.data(), needed, nullptr,
        nullptr);
    if (written <= 0) {
      continue;
    }
    const result<void> applied = apply(utf8_entry);
    if (!applied.has_value()) {
      return applied;
    }
  }
#else
  for (char** entry = environ; (entry != nullptr) && (*entry != nullptr);
       ++entry) {
    const result<void> applied = apply(std::string_view(*entry));
    if (!applied.has_value()) {
      return applied;
    }
  }
#endif
  return result<void>::ok();
}

bool config::contains(std::string_view key) const {
  return store_.find(std::string(key)) != store_.end();
}

std::vector<std::string> config::keys() const {
  std::vector<std::string> out;
  out.reserve(store_.size());
  for (const auto& entry : store_) {
    out.push_back(entry.first);
  }
  std::sort(out.begin(), out.end());
  return out;
}

}  // namespace qcore
