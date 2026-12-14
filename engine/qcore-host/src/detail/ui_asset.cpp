#include "ui_asset.hpp"

#include <array>
#include <cctype>
#include <cstddef>
#include <utility>

namespace qcore::host::detail {
namespace {

constexpr int hex_value(char c) noexcept {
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

bool decode_percent(std::string_view input, std::string& output) {
  output.clear();
  output.reserve(input.size());
  for (std::size_t i = 0; i < input.size(); ++i) {
    const char c = input[i];
    if (c != '%') {
      output.push_back(c);
      continue;
    }
    if (i + 2U >= input.size()) {
      return false;
    }
    const int high = hex_value(input[i + 1U]);
    const int low = hex_value(input[i + 2U]);
    if (high < 0 || low < 0) {
      return false;
    }
    output.push_back(static_cast<char>((high << 4) | low));
    i += 2U;
  }
  return true;
}

}  // namespace

std::optional<std::string> normalize_ui_asset_path(std::string_view url_path) {
  std::string decoded;
  if (!decode_percent(url_path, decoded)) {
    return std::nullopt;
  }
  // One leading slash is the normal form of a URL path; anything else that
  // still looks absolute after that is refused.
  if (!decoded.empty() && decoded.front() == '/') {
    decoded.erase(decoded.begin());
  }
  if (decoded.empty()) {
    return std::nullopt;
  }
  for (const char c : decoded) {
    const auto byte = static_cast<unsigned char>(c);
    if (c == '\\' || c == ':' || byte < 0x20U || byte == 0x7fU) {
      return std::nullopt;
    }
  }
  if (decoded.front() == '/') {
    return std::nullopt;  // "//host/share" or a second leading slash
  }
  std::string normalised;
  normalised.reserve(decoded.size());
  std::size_t start = 0;
  while (start <= decoded.size()) {
    const std::size_t slash = decoded.find('/', start);
    const std::string_view segment(
        decoded.data() + start,
        (slash == std::string::npos ? decoded.size() : slash) - start);
    if (segment.empty() || segment == "." || segment == "..") {
      return std::nullopt;
    }
    if (!normalised.empty()) {
      normalised.push_back('/');
    }
    normalised.append(segment);
    if (slash == std::string::npos) {
      break;
    }
    start = slash + 1U;
  }
  if (normalised.empty()) {
    return std::nullopt;
  }
  return normalised;
}

std::string_view ui_asset_mime_type(std::string_view relative_path) {
  const std::size_t dot = relative_path.find_last_of('.');
  if (dot == std::string_view::npos || dot + 1U >= relative_path.size()) {
    return "application/octet-stream";
  }
  std::string extension;
  for (const char c : relative_path.substr(dot + 1U)) {
    extension.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
  }
  struct entry {
    std::string_view extension;
    std::string_view mime;
  };
  static constexpr std::array<entry, 9> kTable{{
      {".html", "text/html"},
      {".htm", "text/html"},
      {".js", "text/javascript"},
      {".mjs", "text/javascript"},
      {".css", "text/css"},
      {".png", "image/png"},
      {".svg", "image/svg+xml"},
      {".woff2", "font/woff2"},
      {".json", "application/json"},
  }};
  const std::string dotted = "." + extension;
  for (const auto& item : kTable) {
    if (item.extension == dotted) {
      return item.mime;
    }
  }
  return "application/octet-stream";
}

bool ui_asset_is_opaque(std::string_view relative_path) {
  return ui_asset_mime_type(relative_path) == "application/octet-stream";
}

}  // namespace qcore::host::detail
