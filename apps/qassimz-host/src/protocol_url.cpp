#include "protocol_url.hpp"

#include <array>
#include <cctype>
#include <utility>

#include "command_line.hpp"
#include "qcore/error.hpp"
#include "qcore/host/activation.hpp"

namespace qassimz::host_app {
namespace {

constexpr const char* kLogSource = "qassimz.host.protocol";
constexpr std::string_view kSchemePrefix = "qassimz://";

[[nodiscard]] qcore::result<parsed_protocol_url> fail_protocol(
    int code, std::string message) {
  return qcore::result<parsed_protocol_url>::err(
      qcore::make_error(code, std::move(message), kLogSource));
}

[[nodiscard]] int hex_digit_value(char ch) noexcept {
  if (ch >= '0' && ch <= '9') {
    return ch - '0';
  }
  if (ch >= 'a' && ch <= 'f') {
    return 10 + (ch - 'a');
  }
  if (ch >= 'A' && ch <= 'F') {
    return 10 + (ch - 'A');
  }
  return -1;
}

[[nodiscard]] qcore::result<std::string> percent_decode(
    std::string_view encoded) {
  std::string out;
  out.reserve(encoded.size());
  for (std::size_t i = 0; i < encoded.size(); ++i) {
    const char ch = encoded[i];
    if (ch == '%') {
      if (i + 2 >= encoded.size()) {
        return qcore::result<std::string>::err(qcore::make_error(
            qcore::host::kActivationBadRecord,
            "protocol URL contains a truncated percent-escape", kLogSource));
      }
      const int hi = hex_digit_value(encoded[i + 1]);
      const int lo = hex_digit_value(encoded[i + 2]);
      if (hi < 0 || lo < 0) {
        return qcore::result<std::string>::err(qcore::make_error(
            qcore::host::kActivationBadRecord,
            "protocol URL contains an invalid percent-escape", kLogSource));
      }
      const unsigned char byte =
          static_cast<unsigned char>((hi << 4) | lo);
      if (byte < 0x20 || byte == 0x7F) {
        return qcore::result<std::string>::err(qcore::make_error(
            qcore::host::kActivationBadPath,
            "protocol URL contains a control character after decoding",
            kLogSource));
      }
      out.push_back(static_cast<char>(byte));
      i += 2;
    } else {
      const unsigned char byte = static_cast<unsigned char>(ch);
      if (byte < 0x20 || byte == 0x7F) {
        return qcore::result<std::string>::err(qcore::make_error(
            qcore::host::kActivationBadPath,
            "protocol URL contains a control character", kLogSource));
      }
      out.push_back(ch);
    }
  }
  // Verify the percent-decoded bytes form valid UTF-8 (no stray surrogates,
  // overlong sequences, or truncated multi-byte code points).
  std::size_t idx = 0;
  while (idx < out.size()) {
    const auto b0 = static_cast<unsigned char>(out[idx]);
    std::size_t extra = 0;
    std::uint32_t cp = 0;
    if (b0 <= 0x7FU) {
      ++idx;
      continue;
    }
    if (b0 >= 0xC2U && b0 <= 0xDFU) {
      extra = 1;
      cp = b0 & 0x1FU;
    } else if (b0 >= 0xE0U && b0 <= 0xEFU) {
      extra = 2;
      cp = b0 & 0x0FU;
    } else if (b0 >= 0xF0U && b0 <= 0xF4U) {
      extra = 3;
      cp = b0 & 0x07U;
    } else {
      return qcore::result<std::string>::err(qcore::make_error(
          qcore::host::kActivationBadPath,
          "protocol URL contains invalid UTF-8 bytes after decoding",
          kLogSource));
    }
    if (idx + extra >= out.size()) {
      return qcore::result<std::string>::err(qcore::make_error(
          qcore::host::kActivationBadPath,
          "protocol URL contains truncated UTF-8 sequence after decoding",
          kLogSource));
    }
    for (std::size_t k = 1; k <= extra; ++k) {
      const auto bk = static_cast<unsigned char>(out[idx + k]);
      if ((bk & 0xC0U) != 0x80U) {
        return qcore::result<std::string>::err(qcore::make_error(
            qcore::host::kActivationBadPath,
            "protocol URL contains malformed UTF-8 continuation byte",
            kLogSource));
      }
      cp = (cp << 6U) | (bk & 0x3FU);
    }
    const bool overlong =
        (extra == 2 && cp < 0x800U) || (extra == 3 && cp < 0x10000U);
    const bool surrogate = (cp >= 0xD800U && cp <= 0xDFFFU);
    const bool too_high = (cp > 0x10FFFFU);
    if (overlong || surrogate || too_high) {
      return qcore::result<std::string>::err(qcore::make_error(
          qcore::host::kActivationBadPath,
          "protocol URL contains illegal UTF-8 code point after decoding",
          kLogSource));
    }
    idx += 1 + extra;
  }
  return qcore::result<std::string>::ok(std::move(out));
}

[[nodiscard]] bool is_doc_type_char(char ch) noexcept {
  return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9');
}

}  // namespace

bool is_valid_protocol_doc_type(std::string_view doc_type) noexcept {
  if (doc_type.empty() || doc_type.size() > kMaxProtocolDocTypeChars) {
    return false;
  }
  std::size_t segments = 0;
  std::size_t pos = 0;
  while (pos <= doc_type.size()) {
    const std::size_t dot = doc_type.find('.', pos);
    const std::size_t end = dot == std::string_view::npos ? doc_type.size() : dot;
    const std::string_view seg = doc_type.substr(pos, end - pos);
    if (seg.empty()) {
      return false;
    }
    for (const char ch : seg) {
      if (!is_doc_type_char(ch)) {
        return false;
      }
    }
    ++segments;
    if (dot == std::string_view::npos) {
      break;
    }
    pos = dot + 1;
  }
  return segments >= kMinProtocolDocTypeSegments &&
         segments <= kMaxProtocolDocTypeSegments;
}

bool is_protocol_url(std::string_view arg) noexcept {
  return arg.size() >= kSchemePrefix.size() &&
         arg.substr(0, kSchemePrefix.size()) == kSchemePrefix;
}

qcore::result<parsed_protocol_url> parse_protocol_url(std::string_view url) {
  if (url.empty()) {
    return fail_protocol(qcore::host::kActivationBadRecord,
                         "protocol URL is empty");
  }
  if (url.size() > kMaxProtocolUrlChars) {
    return fail_protocol(qcore::host::kActivationBadRecord,
                         "protocol URL exceeds maximum length of 2048 characters");
  }
  for (const char ch : url) {
    const unsigned char byte = static_cast<unsigned char>(ch);
    if (byte < 0x20 || byte == 0x7F) {
      return fail_protocol(qcore::host::kActivationBadPath,
                           "protocol URL contains a control character");
    }
  }
  if (!is_protocol_url(url)) {
    return fail_protocol(qcore::host::kActivationBadOrigin,
                         "protocol URL scheme must be 'qassimz://'");
  }
  const std::string_view remainder = url.substr(kSchemePrefix.size());
  if (remainder.find('#') != std::string_view::npos) {
    return fail_protocol(qcore::host::kActivationBadRecord,
                         "protocol URL fragments are not permitted");
  }
  const std::size_t qpos = remainder.find('?');
  if (qpos == std::string_view::npos) {
    return fail_protocol(qcore::host::kActivationBadRecord,
                         "protocol URL is missing query parameters");
  }
  const std::string_view action = remainder.substr(0, qpos);
  if (action != "open") {
    return fail_protocol(qcore::host::kActivationBadRecord,
                         "protocol URL action must be 'open'");
  }
  const std::string_view query = remainder.substr(qpos + 1);
  if (query.empty()) {
    return fail_protocol(qcore::host::kActivationBadRecord,
                         "protocol URL query string is empty");
  }

  std::optional<std::string> raw_type;
  std::optional<std::string> raw_path;
  std::size_t pos = 0;
  while (pos <= query.size()) {
    const std::size_t amp = query.find('&', pos);
    const std::size_t end = amp == std::string_view::npos ? query.size() : amp;
    const std::string_view pair = query.substr(pos, end - pos);
    if (pair.empty()) {
      return fail_protocol(qcore::host::kActivationBadRecord,
                           "protocol URL contains an empty query parameter");
    }
    const std::size_t eq = pair.find('=');
    if (eq == std::string_view::npos || eq == 0) {
      return fail_protocol(qcore::host::kActivationBadRecord,
                           "protocol URL query parameter is missing '='");
    }
    const std::string_view key = pair.substr(0, eq);
    const std::string_view val = pair.substr(eq + 1);
    if (key == "type") {
      if (raw_type.has_value()) {
        return fail_protocol(qcore::host::kActivationBadRecord,
                             "protocol URL duplicates parameter 'type'");
      }
      raw_type = std::string(val);
    } else if (key == "path") {
      if (raw_path.has_value()) {
        return fail_protocol(qcore::host::kActivationBadRecord,
                             "protocol URL duplicates parameter 'path'");
      }
      raw_path = std::string(val);
    } else {
      return fail_protocol(
          qcore::host::kActivationBadRecord,
          "protocol URL carries unsupported parameter '" + std::string(key) +
              "'");
    }
    if (amp == std::string_view::npos) {
      break;
    }
    pos = amp + 1;
  }

  const std::string raw_path_text = raw_path.value_or(std::string{});
  if (raw_path_text.empty()) {
    return fail_protocol(qcore::host::kActivationBadPath,
                         "protocol URL is missing required parameter 'path'");
  }

  std::string decoded_type;
  const std::string raw_type_text = raw_type.value_or(std::string{});
  if (!raw_type_text.empty()) {
    auto dt = percent_decode(raw_type_text);
    if (!dt.has_value()) {
      return qcore::result<parsed_protocol_url>::err(dt.error());
    }
    decoded_type = std::move(dt).take_value();
    if (!is_valid_protocol_doc_type(decoded_type)) {
      return fail_protocol(
          qcore::host::kActivationBadRecord,
          "protocol URL 'type' does not match reverse-DNS doc-type grammar");
    }
  }

  auto decoded_path_res = percent_decode(raw_path_text);
  if (!decoded_path_res.has_value()) {
    return qcore::result<parsed_protocol_url>::err(decoded_path_res.error());
  }
  const std::string decoded_path = std::move(decoded_path_res).take_value();

  // Enforce every ORDER 54 rule 44 check on the decoded path (not empty,
  // not relative, <= 4096 chars, not device, not UNC, no control chars).
  const std::array<std::string_view, 2> cli_tokens = {"--open", decoded_path};
  const auto path_check = parse_command_line_args(cli_tokens);
  if (!path_check.has_value()) {
    return qcore::result<parsed_protocol_url>::err(path_check.error());
  }
  if (!path_check.value().has_value()) {
    return fail_protocol(qcore::host::kActivationBadPath,
                         "protocol URL 'path' did not resolve to a valid path");
  }

  parsed_protocol_url out;
  out.action = "open";
  out.doc_type = std::move(decoded_type);
  out.path = path_check.value().value_or(std::string{});
  return qcore::result<parsed_protocol_url>::ok(std::move(out));
}

protocol_open_policy::protocol_open_policy(
    std::vector<std::filesystem::path> known_roots)
    : known_roots_(std::move(known_roots)) {}

bool protocol_open_policy::is_in_known_root(
    const std::filesystem::path& path) const {
  const std::filesystem::path normalized = path.lexically_normal();
  for (const std::filesystem::path& root : known_roots_) {
    if (root.empty()) {
      continue;
    }
    const std::filesystem::path norm_root = root.lexically_normal();
    auto root_it = norm_root.begin();
    auto path_it = normalized.begin();
    bool prefix_match = true;
    while (root_it != norm_root.end()) {
      if (root_it->empty()) {
        ++root_it;
        continue;
      }
      if (path_it == normalized.end() || *root_it != *path_it) {
        prefix_match = false;
        break;
      }
      ++root_it;
      ++path_it;
    }
    if (prefix_match) {
      return true;
    }
  }
  return false;
}

std::optional<protocol_open_policy::decision>
protocol_open_policy::remembered(std::string_view path) const {
  const auto it = session_decisions_.find(path);
  if (it == session_decisions_.end()) {
    return std::nullopt;
  }
  return it->second;
}

void protocol_open_policy::remember(std::string path, decision choice) {
  session_decisions_[std::move(path)] = choice;
}

}  // namespace qassimz::host_app
