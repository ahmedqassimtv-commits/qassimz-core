#include "pipl.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/plugin/aex/errors.hpp"

namespace qcore::plugin::aex::detail {
namespace {

constexpr std::string_view kCategory = "qcore.plugin";
constexpr std::uint32_t kMaxPiplProperties = 64U;
constexpr std::size_t kFourCharCodeLength = 4U;

struct byte_range {
  std::size_t offset = 0;
  std::size_t limit = 0;
};

bool read_u32(std::span<const std::uint8_t> bytes, std::size_t offset,
              std::uint32_t& out) {
  if (offset > bytes.size() || bytes.size() - offset < 4U) {
    return false;
  }
  std::uint32_t value = 0;
  for (std::size_t i = 0; i < 4U; ++i) {
    value |= static_cast<std::uint32_t>(bytes[offset + i]) << (8U * i);
  }
  out = value;
  return true;
}

bool is_four_char_code(std::span<const std::uint8_t> bytes,
                       std::size_t offset) {
  for (std::size_t i = 0; i < kFourCharCodeLength; ++i) {
    const std::uint8_t c = bytes[offset + i];
    if (c < 0x20U || c > 0x7EU) {
      return false;
    }
  }
  return true;
}

std::string four_char_code(std::span<const std::uint8_t> bytes,
                           std::size_t offset) {
  std::string out;
  for (std::size_t i = 0; i < kFourCharCodeLength; ++i) {
    out.push_back(static_cast<char>(bytes[offset + i]));
  }
  return out;
}

// A PiPL string property is a one-byte length followed by that many bytes.
bool read_length_prefixed_string(std::span<const std::uint8_t> bytes,
                                 byte_range range, std::string& out) {
  if (range.offset >= range.limit) {
    return false;
  }
  const std::size_t length = bytes[range.offset];
  const std::size_t start = range.offset + 1U;
  if (start > range.limit || range.limit - start < length) {
    return false;
  }
  out.clear();
  for (std::size_t i = 0; i < length; ++i) {
    out.push_back(static_cast<char>(bytes[start + i]));
  }
  return true;
}

// `length_includes_header` selects between the two ways a PiPL property size
// has been written in the wild: the size of the data alone, or the size of
// the key and size fields plus the data. The caller tries the first and falls
// back to the second, and the parse that lands on printable keys wins.
std::optional<pipl_info> parse_with(std::span<const std::uint8_t> bytes,
                                    bool length_includes_header) {
  std::uint32_t version = 0;
  std::uint32_t count = 0;
  if (!read_u32(bytes, 0U, version) || !read_u32(bytes, 4U, count)) {
    return std::nullopt;
  }
  if (count > kMaxPiplProperties) {
    return std::nullopt;
  }
  pipl_info info;
  info.version = version;
  std::size_t cursor = 8U;
  for (std::uint32_t i = 0; i < count; ++i) {
    if (cursor > bytes.size() || bytes.size() - cursor < 8U) {
      return std::nullopt;
    }
    if (!is_four_char_code(bytes, cursor)) {
      return std::nullopt;
    }
    const std::string key = four_char_code(bytes, cursor);
    std::uint32_t length = 0;
    if (!read_u32(bytes, cursor + 4U, length)) {
      return std::nullopt;
    }
    std::size_t data_size = length;
    if (length_includes_header) {
      if (length < 8U) {
        return std::nullopt;
      }
      data_size = length - 8U;
    }
    const std::size_t data = cursor + 8U;
    if (data > bytes.size() || bytes.size() - data < data_size) {
      return std::nullopt;
    }
    pipl_property property;
    property.key = key;
    property.size = static_cast<std::uint32_t>(data_size);
    info.properties.push_back(std::move(property));
    if (key == "kind" && data_size >= kFourCharCodeLength) {
      info.kind = four_char_code(bytes, data);
    } else if (key == "name" || key == "catg") {
      byte_range range;
      range.offset = data;
      range.limit = data + data_size;
      std::string text;
      if (read_length_prefixed_string(bytes, range, text)) {
        if (key == "name") {
          info.name = std::move(text);
        } else {
          info.category = std::move(text);
        }
      }
    }
    cursor = data + data_size;
  }
  return info;
}

}  // namespace

result<pipl_info> parse_pipl(std::span<const std::uint8_t> bytes) {
  std::optional<pipl_info> info = parse_with(bytes, false);
  if (!info.has_value()) {
    info = parse_with(bytes, true);
  }
  if (!info.has_value()) {
    return result<pipl_info>::err(make_error(
        errors::kPluginPiplMalformed,
        "PiPL property list does not parse under either size convention",
        std::string(kCategory)));
  }
  return result<pipl_info>::ok(std::move(info).value());
}

}  // namespace qcore::plugin::aex::detail
