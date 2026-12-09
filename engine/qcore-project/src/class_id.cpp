// qcore::project::class_id implementation (ORDER 65 item 2, Stage C).
#include "qcore/project/class_id.hpp"

#include <array>
#include <cstddef>
#include <string>
#include <string_view>

#include "detail/error_util.hpp"

namespace qcore::project {
namespace {

constexpr std::size_t kByteCount = 16;
constexpr std::size_t kDigitCount = kByteCount * 2;
constexpr std::size_t kDashedLength = 36;

// The three dash positions of the 8-4-4-4-12 form: after bytes 4, 6, 8, 10.
[[nodiscard]] constexpr bool is_dash_position(std::size_t offset) noexcept {
  return offset == 8 || offset == 13 || offset == 18 || offset == 23;
}

// -1 for anything that is not a hex digit.
[[nodiscard]] constexpr int hex_value(char digit) noexcept {
  if (digit >= '0' && digit <= '9') {
    return digit - '0';
  }
  if (digit >= 'a' && digit <= 'f') {
    return (digit - 'a') + 10;
  }
  if (digit >= 'A' && digit <= 'F') {
    return (digit - 'A') + 10;
  }
  return -1;
}

}  // namespace

bool class_id::is_zero() const noexcept {
  for (const std::uint8_t byte : bytes) {
    if (byte != 0U) {
      return false;
    }
  }
  return true;
}

std::string class_id::to_string() const {
  constexpr char kHex[] = "0123456789abcdef";
  std::string text;
  text.reserve(kDashedLength);
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    if (i == 4 || i == 6 || i == 8 || i == 10) {
      text.push_back('-');
    }
    text.push_back(kHex[bytes[i] >> 4U]);
    text.push_back(kHex[bytes[i] & 0x0FU]);
  }
  return text;
}

result<class_id> class_id::parse(std::string_view text) {
  if (text.size() != kDigitCount && text.size() != kDashedLength) {
    return result<class_id>::err(detail::project_error(
        errors::kInvalidArgument,
        "class id must be 32 hex digits or the dashed 8-4-4-4-12 form: '" +
            std::string(text) + "' has " + std::to_string(text.size()) +
            " characters"));
  }
  std::array<char, kDigitCount> digits{};
  std::size_t count = 0;
  for (std::size_t offset = 0; offset < text.size(); ++offset) {
    const char character = text[offset];
    if (character == '-') {
      if (text.size() != kDashedLength || !is_dash_position(offset)) {
        return result<class_id>::err(detail::project_error(
            errors::kInvalidArgument,
            "class id has a dash at offset " + std::to_string(offset) +
                ": '" + std::string(text) + "'"));
      }
      continue;
    }
    if (count == kDigitCount) {
      return result<class_id>::err(detail::project_error(
          errors::kInvalidArgument,
          "class id has more than 32 hex digits: '" + std::string(text) + "'"));
    }
    digits[count] = character;
    ++count;
  }
  if (count != kDigitCount) {
    return result<class_id>::err(detail::project_error(
        errors::kInvalidArgument,
        "class id has " + std::to_string(count) +
            " hex digits, not 32: '" + std::string(text) + "'"));
  }
  class_id parsed{};
  for (std::size_t i = 0; i < kByteCount; ++i) {
    const int high = hex_value(digits[2U * i]);
    const int low = hex_value(digits[(2U * i) + 1U]);
    if (high < 0 || low < 0) {
      return result<class_id>::err(detail::project_error(
          errors::kInvalidArgument,
          "class id has a non-hex digit: '" + std::string(text) + "'"));
    }
    parsed.bytes[i] = static_cast<std::uint8_t>((high * 16) + low);
  }
  return result<class_id>::ok(parsed);
}

}  // namespace qcore::project
