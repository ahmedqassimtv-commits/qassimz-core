// qcore::json — strict JSON value + parser + serializer, extracted from
// qcore-host's bridge (Phase 05 PR 3, Instinct pin: shared internal JSON
// target, never copied). Behavior is byte-identical to the bridge
// original: objects/strings/numbers/booleans/null only, arrays rejected,
// duplicate keys rejected, trailing data rejected, depth capped at
// kMaxJsonDepth, parse errors start with "bad_json: ".
#include "qcore/json/json.hpp"

#include "qcore/verify.hpp"

#include <charconv>
#include <clocale>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#if !defined(_WIN32)
#include <locale.h>
#endif
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace qcore::json {
namespace {

qcore::error json_error(const std::string& message) {
  return qcore::error{qcore::errors::kInvalidArgument, message, "json"};
}

bool is_digit(char c) { return c >= '0' && c <= '9'; }

// F-17: strtod pinned to the "C" locale (decimal separator '.'),
// independent of the process C locale. The locale object is
// created once and intentionally never freed (process-lifetime,
// like the C locale itself).
double strtod_c_locale(const char* text, char** end) {
#if defined(_WIN32)
  static const _locale_t c_locale = _create_locale(LC_ALL, "C");
  if (c_locale == nullptr) {
    if (end != nullptr) {
      *end = const_cast<char*>(text);
    }
    return 0.0;
  }
  return _strtod_l(text, end, c_locale);
#else
  static const locale_t c_locale = newlocale(LC_ALL_MASK, "C", nullptr);
  if (c_locale == static_cast<locale_t>(0)) {
    if (end != nullptr) {
      *end = const_cast<char*>(text);
    }
    return 0.0;
  }
  return strtod_l(text, end, c_locale);
#endif
}

int hex_value(char c) {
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

// Appends `code_point` as UTF-8 (code points here come from \u escapes,
// so the value is at most U+10FFFF after surrogate-pair combining).
void append_utf8(std::string& out, std::uint32_t code_point) {
  if (code_point < 0x80U) {
    out.push_back(static_cast<char>(code_point));
  } else if (code_point < 0x800U) {
    out.push_back(static_cast<char>(0xC0U | (code_point >> 6U)));
    out.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
  } else if (code_point < 0x10000U) {
    out.push_back(static_cast<char>(0xE0U | (code_point >> 12U)));
    out.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
  } else {
    out.push_back(static_cast<char>(0xF0U | (code_point >> 18U)));
    out.push_back(static_cast<char>(0x80U | ((code_point >> 12U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
  }
}

// Appends a JSON string literal (quotes + escapes per JSON).
void append_escaped_string(std::string& out, std::string_view value) {
  static constexpr char kHex[] = "0123456789abcdef";
  out.push_back('"');
  for (const char ch : value) {
    const auto c = static_cast<unsigned char>(ch);
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20U) {
          out += "\\u00";
          out.push_back(kHex[(c >> 4U) & 0xFU]);
          out.push_back(kHex[c & 0xFU]);
        } else {
          out.push_back(ch);
        }
        break;
    }
  }
  out.push_back('"');
}

// Formats a stored double for compact JSON: integral values print without
// a fraction, non-integral values use std::to_chars (shortest round-trip).
std::string format_number(double value) {
  if (value == std::trunc(value) && value >= -9223372036854775808.0 &&
      value < 9223372036854775808.0) {
    const auto as_int = static_cast<std::int64_t>(value);
    char buffer[32];
    const auto converted = std::to_chars(buffer, buffer + sizeof(buffer), as_int);
    return std::string(buffer, converted.ptr);
  }
  char buffer[64];
  const auto converted = std::to_chars(buffer, buffer + sizeof(buffer), value);
  return std::string(buffer, converted.ptr);
}

// Exact integer literals: a JSON number with no fraction and no
// exponent is parsed as an integer when it fits int64 or uint64, so a
// value above 2^53 keeps every digit instead of being rounded through
// a double (the qcore-json integer defect). Anything else -- a
// fractional or exponent literal, or an integer wider than 64 bits --
// returns std::nullopt and takes the double path unchanged.
std::optional<value> integer_value_from_token(std::string_view token) {
  const char* begin = token.data();
  const char* end = begin + token.size();
  if (begin == end) {
    return std::nullopt;
  }
  std::int64_t signed_value = 0;
  const std::from_chars_result signed_result =
      std::from_chars(begin, end, signed_value);
  if (signed_result.ec == std::errc{} && signed_result.ptr == end) {
    return value::integer(signed_value);
  }
  std::uint64_t unsigned_value = 0;
  const std::from_chars_result unsigned_result =
      std::from_chars(begin, end, unsigned_value);
  if (unsigned_result.ec == std::errc{} && unsigned_result.ptr == end) {
    return value::unsigned_integer(unsigned_value);
  }
  return std::nullopt;
}

qcore::result<value> bad_json(const std::string& detail) {
  return qcore::result<value>::err(json_error("bad_json: " + detail));
}

qcore::result<std::string> bad_json_string(const std::string& detail) {
  return qcore::result<std::string>::err(json_error("bad_json: " + detail));
}

qcore::result<std::uint32_t> bad_json_u32(const std::string& detail) {
  return qcore::result<std::uint32_t>::err(json_error("bad_json: " + detail));
}

class parser {
 public:
  explicit parser(std::string_view text, parse_options options = {})
      : text_(text), options_(options) {}

  qcore::result<value> parse() {
    qcore::result<value> value = parse_value(0);
    if (!value.has_value()) {
      return value;
    }
    skip_whitespace();
    if (pos_ != text_.size()) {
      return bad_json("trailing data after top-level value");
    }
    return value;
  }

 private:
  void skip_whitespace() {
    while (pos_ < text_.size() &&
           (text_[pos_] == ' ' || text_[pos_] == '\t' || text_[pos_] == '\n' ||
            text_[pos_] == '\r')) {
      ++pos_;
    }
  }

  bool consume_literal(std::string_view word) {
    if (text_.substr(pos_, word.size()) != word) {
      return false;
    }
    pos_ += word.size();
    return true;
  }

  qcore::result<value> parse_value(std::size_t depth) {
    if (depth > kMaxJsonDepth) {
      return bad_json("maximum JSON depth exceeded");
    }
    skip_whitespace();
    if (pos_ >= text_.size()) {
      return bad_json("unexpected end of input");
    }
    const char c = text_[pos_];
    if (c == '{') {
      return parse_object(depth);
    }
    if (c == '"') {
      qcore::result<std::string> parsed = parse_string();
      if (!parsed.has_value()) {
        return qcore::result<value>::err(parsed.error());
      }
      return qcore::result<qcore::json::value>::ok(qcore::json::value::string(parsed.value()));
    }
    if (c == '[') {
      if (!options_.allow_arrays) {
        return bad_json("arrays are not supported");
      }
      return parse_array(depth);
    }
    if (c == 't') {
      if (!consume_literal("true")) {
        return bad_json("invalid literal");
      }
      return qcore::result<qcore::json::value>::ok(qcore::json::value::boolean(true));
    }
    if (c == 'f') {
      if (!consume_literal("false")) {
        return bad_json("invalid literal");
      }
      return qcore::result<qcore::json::value>::ok(qcore::json::value::boolean(false));
    }
    if (c == 'n') {
      if (!consume_literal("null")) {
        return bad_json("invalid literal");
      }
      return qcore::result<value>::ok(value());
    }
    if (c == '-' || is_digit(c)) {
      return parse_number();
    }
    return bad_json("unexpected character in JSON");
  }

  qcore::result<value> parse_array(std::size_t depth) {
    // text_[pos_] == '['.
    ++pos_;
    skip_whitespace();
    value::array_type elements;
    if (pos_ < text_.size() && text_[pos_] == ']') {
      ++pos_;
      return qcore::result<value>::ok(value::array(std::move(elements)));
    }
    while (true) {
      skip_whitespace();
      if (pos_ >= text_.size()) {
        return bad_json("unexpected end of input in array");
      }
      qcore::result<value> elem = parse_value(depth + 1);
      if (!elem.has_value()) {
        return elem;
      }
      elements.push_back(std::move(elem).take_value());
      skip_whitespace();
      if (pos_ >= text_.size()) {
        return bad_json("unexpected end of input in array");
      }
      if (text_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (text_[pos_] == ']') {
        ++pos_;
        return qcore::result<value>::ok(value::array(std::move(elements)));
      }
      return bad_json("expected ',' or ']' in array");
    }
  }

  qcore::result<value> parse_object(std::size_t depth) {
    // text_[pos_] == '{'.
    ++pos_;
    skip_whitespace();
    value::object_type members;
    if (pos_ < text_.size() && text_[pos_] == '}') {
      ++pos_;
      return qcore::result<qcore::json::value>::ok(qcore::json::value::object(std::move(members)));
    }
    std::unordered_set<std::string> seen_keys;
    while (true) {
      skip_whitespace();
      if (pos_ >= text_.size()) {
        return bad_json("unexpected end of input in object");
      }
      if (text_[pos_] != '"') {
        return bad_json("expected string key in object");
      }
      qcore::result<std::string> key = parse_string();
      if (!key.has_value()) {
        return qcore::result<value>::err(key.error());
      }
      if (!seen_keys.insert(key.value()).second) {
        return bad_json("duplicate key '" + key.value() + "'");
      }
      skip_whitespace();
      if (pos_ >= text_.size() || text_[pos_] != ':') {
        return bad_json("expected ':' after object key");
      }
      ++pos_;
      qcore::result<value> value = parse_value(depth + 1);
      if (!value.has_value()) {
        return value;
      }
      members.emplace_back(key.value(), value.value());
      skip_whitespace();
      if (pos_ >= text_.size()) {
        return bad_json("unexpected end of input in object");
      }
      if (text_[pos_] == ',') {
        ++pos_;
        continue;
      }
      if (text_[pos_] == '}') {
        ++pos_;
        return qcore::result<qcore::json::value>::ok(qcore::json::value::object(std::move(members)));
      }
      return bad_json("expected ',' or '}' in object");
    }
  }

  qcore::result<std::uint32_t> parse_hex4() {
    if (pos_ + 4U > text_.size()) {
      return bad_json_u32("invalid \\u escape in string");
    }
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) {
      const int digit = hex_value(text_[pos_ + i]);
      if (digit < 0) {
        return bad_json_u32("invalid \\u escape in string");
      }
      value = (value << 4U) | static_cast<std::uint32_t>(digit);
    }
    pos_ += 4;
    return qcore::result<std::uint32_t>::ok(value);
  }

  qcore::result<std::string> parse_string() {
    // text_[pos_] == '"'.
    ++pos_;
    std::string out;
    while (true) {
      if (pos_ >= text_.size()) {
        return bad_json_string("unterminated string");
      }
      const auto c = static_cast<unsigned char>(text_[pos_]);
      ++pos_;
      if (c == '"') {
        return qcore::result<std::string>::ok(std::move(out));
      }
      if (c < 0x20U) {
        return bad_json_string("unescaped control character in string");
      }
      if (c != '\\') {
        out.push_back(static_cast<char>(c));
        continue;
      }
      if (pos_ >= text_.size()) {
        return bad_json_string("unterminated escape sequence in string");
      }
      const char esc = text_[pos_];
      ++pos_;
      switch (esc) {
        case '"':
          out.push_back('"');
          break;
        case '\\':
          out.push_back('\\');
          break;
        case '/':
          out.push_back('/');
          break;
        case 'b':
          out.push_back('\b');
          break;
        case 'f':
          out.push_back('\f');
          break;
        case 'n':
          out.push_back('\n');
          break;
        case 'r':
          out.push_back('\r');
          break;
        case 't':
          out.push_back('\t');
          break;
        case 'u': {
          qcore::result<std::uint32_t> parsed = parse_hex4();
          if (!parsed.has_value()) {
            return qcore::result<std::string>::err(parsed.error());
          }
          std::uint32_t code_point = parsed.value();
          if (code_point >= 0xD800U && code_point <= 0xDBFFU) {
            // High surrogate: a low surrogate must follow as \uXXXX.
            if (pos_ + 1U >= text_.size() || text_[pos_] != '\\' ||
                text_[pos_ + 1U] != 'u') {
              return bad_json_string("lone high surrogate in string escape");
            }
            pos_ += 2;
            qcore::result<std::uint32_t> low = parse_hex4();
            if (!low.has_value()) {
              return qcore::result<std::string>::err(low.error());
            }
            const std::uint32_t low_value = low.value();
            if (low_value < 0xDC00U || low_value > 0xDFFFU) {
              return bad_json_string("lone high surrogate in string escape");
            }
            code_point = 0x10000U + ((code_point - 0xD800U) << 10U) +
                         (low_value - 0xDC00U);
          } else if (code_point >= 0xDC00U && code_point <= 0xDFFFU) {
            return bad_json_string("lone low surrogate in string escape");
          }
          append_utf8(out, code_point);
          break;
        }
        default:
          return bad_json_string("invalid escape sequence in string");
      }
    }
  }

  qcore::result<value> parse_number() {
    const std::size_t start = pos_;
    if (pos_ < text_.size() && text_[pos_] == '-') {
      ++pos_;
    }
    if (pos_ >= text_.size()) {
      return bad_json("unexpected end of input in number");
    }
    if (text_[pos_] == '0') {
      ++pos_;
    } else if (text_[pos_] >= '1' && text_[pos_] <= '9') {
      while (pos_ < text_.size() && is_digit(text_[pos_])) {
        ++pos_;
      }
    } else {
      return bad_json("expected digit in number");
    }
    if (pos_ < text_.size() && is_digit(text_[pos_])) {
      return bad_json("leading zero in number");
    }
    if (pos_ < text_.size() && text_[pos_] == '.') {
      ++pos_;
      if (pos_ >= text_.size() || !is_digit(text_[pos_])) {
        return bad_json("expected digit after decimal point in number");
      }
      while (pos_ < text_.size() && is_digit(text_[pos_])) {
        ++pos_;
      }
    }
    if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
      ++pos_;
      if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) {
        ++pos_;
      }
      if (pos_ >= text_.size() || !is_digit(text_[pos_])) {
        return bad_json("expected digit in exponent of number");
      }
      while (pos_ < text_.size() && is_digit(text_[pos_])) {
        ++pos_;
      }
    }
    // The grammar above was validated, so the conversion must
    // consume the token; only a non-finite result (e.g. 1e999) is
    // still a failure. An underflowing value (e.g. 1e-999) stays
    // finite and is accepted.
    // F-17: std::strtod follows the C locale's decimal separator,
    // so under a comma-decimal locale "1.5" would parse as 1 and
    // fail the full-consumption check. Convert with an explicit
    // "C" locale instead (strtod_l / _strtod_l): same overflow
    // semantics as before (HUGE_VAL on overflow, finite 0/subnormal
    // on underflow), decimal separator pinned to '.'. Grammar is
    // unchanged (validated above).
    const std::string token(text_.substr(start, pos_ - start));
    // JSON-01: an integer literal keeps its exact value; only a
    // literal that does not fit int64/uint64, or that carries a
    // fraction or exponent, is converted through a double.
    if (token.find_first_of(".eE") == std::string::npos) {
      std::optional<qcore::json::value> exact =
          integer_value_from_token(token);
      if (exact.has_value()) {
        return qcore::result<qcore::json::value>::ok(std::move(*exact));
      }
    }
    char* end = nullptr;
    const double value = strtod_c_locale(token.c_str(), &end);
    if (end != token.c_str() + token.size()) {
      return bad_json("invalid number");
    }
    if (!std::isfinite(value)) {
      return bad_json("number out of range");
    }
    return qcore::result<qcore::json::value>::ok(qcore::json::value::number(value));
  }

  std::string_view text_;
  std::size_t pos_ = 0;
  parse_options options_;
};

}  // namespace

// ---------------------------------------------------------------------------
// value
// ---------------------------------------------------------------------------

value::value() = default;

value value::boolean(bool v) {
  value result;
  result.kind_ = kind::boolean;
  result.boolean_ = v;
  return result;
}

value value::number(double v) {
  // JSON-01: NaN/Inf have no JSON representation. Storing one is a
  // programmer error (the parser already rejects non-finite input
  // with a parse error), so this aborts via QCORE_VERIFY in every
  // build instead of silently producing unserializable values.
  QCORE_VERIFY(std::isfinite(v));
  value result;
  result.kind_ = kind::number;
  result.number_ = v;
  return result;
}

value value::integer(std::int64_t v) {
  // The exact value is stored beside the double view: v above 2^53
  // does not survive static_cast<double>, and a caller that serializes
  // this value must get the digits it supplied (qcore-json integer
  // defect).
  value result;
  result.kind_ = kind::number;
  result.number_ = static_cast<double>(v);
  result.integral_ = integral_kind::signed_value;
  result.signed_integer_ = v;
  return result;
}

value value::unsigned_integer(std::uint64_t v) {
  value result;
  result.kind_ = kind::number;
  result.number_ = static_cast<double>(v);
  result.integral_ = integral_kind::unsigned_value;
  result.unsigned_integer_ = v;
  return result;
}

value value::string(std::string v) {
  value result;
  result.kind_ = kind::string;
  result.string_ = std::move(v);
  return result;
}

value value::object(object_type v) {
  value result;
  result.kind_ = kind::object;
  result.object_ = std::move(v);
  return result;
}

value value::array(array_type v) {
  value result;
  result.kind_ = kind::array;
  result.array_ = std::move(v);
  return result;
}

bool value::as_boolean() const {
  QCORE_VERIFY(kind_ == kind::boolean);
  return boolean_;
}

double value::as_number() const {
  QCORE_VERIFY(kind_ == kind::number);
  return number_;
}

qcore::result<std::int64_t> value::as_integer() const {
  QCORE_VERIFY(kind_ == kind::number);
  switch (integral_) {
    case integral_kind::signed_value:
      return qcore::result<std::int64_t>::ok(signed_integer_);
    case integral_kind::unsigned_value:
      if (unsigned_integer_ >
          static_cast<std::uint64_t>(
              std::numeric_limits<std::int64_t>::max())) {
        return qcore::result<std::int64_t>::err(
            json_error("as_integer: value does not fit int64"));
      }
      return qcore::result<std::int64_t>::ok(
          static_cast<std::int64_t>(unsigned_integer_));
    case integral_kind::none:
      break;
  }
  // A plain double is an exact int64 only when it is integral and in
  // range; 2^53 is the largest value at which every integer is
  // representable, so anything above it that is not already an exact
  // integer here is reported rather than rounded.
  if (!std::isfinite(number_) || number_ != std::trunc(number_) ||
      number_ < -9223372036854775808.0 ||
      number_ >= 9223372036854775808.0) {
    return qcore::result<std::int64_t>::err(
        json_error("as_integer: value is not an exact int64"));
  }
  return qcore::result<std::int64_t>::ok(
      static_cast<std::int64_t>(number_));
}

qcore::result<std::uint64_t> value::as_unsigned_integer() const {
  QCORE_VERIFY(kind_ == kind::number);
  switch (integral_) {
    case integral_kind::unsigned_value:
      return qcore::result<std::uint64_t>::ok(unsigned_integer_);
    case integral_kind::signed_value:
      if (signed_integer_ < 0) {
        return qcore::result<std::uint64_t>::err(
            json_error("as_unsigned_integer: value is negative"));
      }
      return qcore::result<std::uint64_t>::ok(
          static_cast<std::uint64_t>(signed_integer_));
    case integral_kind::none:
      break;
  }
  if (!std::isfinite(number_) || number_ != std::trunc(number_) ||
      number_ < 0.0 || number_ >= 18446744073709551616.0) {
    return qcore::result<std::uint64_t>::err(
        json_error("as_unsigned_integer: value is not an exact uint64"));
  }
  return qcore::result<std::uint64_t>::ok(
      static_cast<std::uint64_t>(number_));
}

std::string value::format_exact_integer() const {
  char buffer[32];
  if (integral_ == integral_kind::signed_value) {
    const auto converted =
        std::to_chars(buffer, buffer + sizeof(buffer), signed_integer_);
    return std::string(buffer, converted.ptr);
  }
  const auto converted =
      std::to_chars(buffer, buffer + sizeof(buffer), unsigned_integer_);
  return std::string(buffer, converted.ptr);
}

const std::string& value::as_string() const {
  QCORE_VERIFY(kind_ == kind::string);
  return string_;
}

const value::object_type& value::as_object() const {
  QCORE_VERIFY(kind_ == kind::object);
  return object_;
}

const value::array_type& value::as_array() const {
  QCORE_VERIFY(kind_ == kind::array);
  return array_;
}

const value* value::find(std::string_view key) const {
  if (kind_ != kind::object) {
    return nullptr;
  }
  for (const auto& member : object_) {
    if (member.first == key) {
      return &member.second;
    }
  }
  return nullptr;
}

std::string value::to_string() const {
  switch (kind_) {
    case kind::null:
      return "null";
    case kind::boolean:
      return boolean_ ? "true" : "false";
    case kind::number:
      if (integral_ != integral_kind::none) {
        return format_exact_integer();
      }
      return format_number(number_);
    case kind::string: {
      std::string out;
      append_escaped_string(out, string_);
      return out;
    }
    case kind::object: {
      std::string out;
      out.push_back('{');
      bool first = true;
      for (const auto& member : object_) {
        if (!first) {
          out.push_back(',');
        }
        first = false;
        append_escaped_string(out, member.first);
        out.push_back(':');
        out += member.second.to_string();
      }
      out.push_back('}');
      return out;
    }
    case kind::array: {
      std::string out;
      out.push_back('[');
      bool first = true;
      for (const auto& elem : array_) {
        if (!first) {
          out.push_back(',');
        }
        first = false;
        out += elem.to_string();
      }
      out.push_back(']');
      return out;
    }
  }
  return "null";  // Unreachable: every kind is handled above.
}

// ---------------------------------------------------------------------------
// parse_json
// ---------------------------------------------------------------------------

qcore::result<value> parse(const std::string& text) {
  return parse(text, parse_options{});
}

qcore::result<value> parse(const std::string& text, parse_options options) {
  parser p(text, options);
  return p.parse();
}

}  // namespace qcore::json
