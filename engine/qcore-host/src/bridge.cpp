// engine/qcore-host/src/bridge.cpp — structured messaging protocol v1
// (Phase 3, Step 2). Pure logic, headless-testable: the JSON value type,
// the strict parser, the validation pipeline, and the builtin handlers.
//
// No Windows/WebView2 headers here (isolation rule, plan §2.1). No JSON
// library: the parser below is written from scratch. No exceptions:
// parse errors and handler failures are qcore::result values.

#include "qcore/host/bridge.hpp"

#include "qcore/build_info.hpp"
#include "qcore/host/security.hpp"
#include "qcore/host/webview.hpp"
#include "qcore/memory_monitor.hpp"
#include "qcore/version.hpp"

#include <cassert>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace qcore::host {

namespace {

// ---------------------------------------------------------------------------
// Small helpers (anonymous namespace — no globals, no new API surface).
// ---------------------------------------------------------------------------

qcore::error bridge_error(const std::string& message) {
  return qcore::error{qcore::errors::kInvalidArgument, message, "host.bridge"};
}

bool is_digit(char c) { return c >= '0' && c <= '9'; }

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

// Response builders (exact field order, via json_value so serialization
// stays deterministic).
json_value success_response_json(const std::string& id, const json_value& result) {
  json_value::object_type root;
  root.emplace_back("v", json_value::integer(1));
  root.emplace_back("id", json_value::string(id));
  root.emplace_back("ok", json_value::boolean(true));
  root.emplace_back("result", result);
  return json_value::object(std::move(root));
}

// `message_error` bundles code + message, so the builder takes two
// parameters of different types instead of three swappable strings.
json_value error_response_json(const std::string& id,
                               const message_error& error) {
  json_value::object_type error_object;
  error_object.emplace_back("code", json_value::string(error.code));
  error_object.emplace_back("message", json_value::string(error.message));
  json_value::object_type root;
  root.emplace_back("v", json_value::integer(1));
  root.emplace_back("id", json_value::string(id));
  root.emplace_back("ok", json_value::boolean(false));
  root.emplace_back("error", json_value::object(std::move(error_object)));
  return json_value::object(std::move(root));
}

// The response echoes the request id only when it is itself a valid
// non-empty string of at most kMaxMessageIdLength chars; otherwise "".
std::string echo_id_for(const json_value& top) {
  const json_value* id = top.find("id");
  if (id == nullptr || !id->is_string()) {
    return {};
  }
  const std::string& value = id->as_string();
  if (value.empty() || value.size() > kMaxMessageIdLength) {
    return {};
  }
  return value;
}

// Logging helpers: one record per incoming message — debug for a message
// that was dispatched successfully, warning for any validation failure
// (including drops). Fields carry type/id/size or code/id/size only,
// never payload contents. A null logger means no logging at all.
void log_handled(qcore::logging::logger* logger, const std::string& type,
                 const std::string& id, std::size_t size) {
  if (logger == nullptr) {
    return;
  }
  logger->log(qcore::logging::level::debug, "message handled", "host.bridge",
              std::vector<qcore::logging::field>{{"type", type},
                                                 {"id", id},
                                                 {"size", std::to_string(size)}});
}

void log_rejected(qcore::logging::logger* logger, const std::string& code,
                  const std::string& id, std::size_t size) {
  if (logger == nullptr) {
    return;
  }
  logger->log(qcore::logging::level::warning, "message rejected: " + code,
              "host.bridge",
              std::vector<qcore::logging::field>{{"code", code},
                                                 {"id", id},
                                                 {"size", std::to_string(size)}});
}

// ---------------------------------------------------------------------------
// Strict JSON parser (values: object/string/number/true/false/null only;
// arrays rejected; duplicate keys rejected; trailing data rejected; depth
// capped at kMaxJsonDepth). Recursive, but the depth cap bounds the stack.
// Parse failures are return values, never throws.
// ---------------------------------------------------------------------------

qcore::result<json_value> bad_json(const std::string& detail) {
  return qcore::result<json_value>::err(bridge_error("bad_json: " + detail));
}

qcore::result<std::string> bad_json_string(const std::string& detail) {
  return qcore::result<std::string>::err(bridge_error("bad_json: " + detail));
}

qcore::result<std::uint32_t> bad_json_u32(const std::string& detail) {
  return qcore::result<std::uint32_t>::err(bridge_error("bad_json: " + detail));
}

class json_parser {
 public:
  explicit json_parser(std::string_view text) : text_(text) {}

  qcore::result<json_value> parse() {
    qcore::result<json_value> value = parse_value(0);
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

  qcore::result<json_value> parse_value(std::size_t depth) {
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
        return qcore::result<json_value>::err(parsed.error());
      }
      return qcore::result<json_value>::ok(json_value::string(parsed.value()));
    }
    if (c == '[') {
      return bad_json("arrays are not supported");
    }
    if (c == 't') {
      if (!consume_literal("true")) {
        return bad_json("invalid literal");
      }
      return qcore::result<json_value>::ok(json_value::boolean(true));
    }
    if (c == 'f') {
      if (!consume_literal("false")) {
        return bad_json("invalid literal");
      }
      return qcore::result<json_value>::ok(json_value::boolean(false));
    }
    if (c == 'n') {
      if (!consume_literal("null")) {
        return bad_json("invalid literal");
      }
      return qcore::result<json_value>::ok(json_value());
    }
    if (c == '-' || is_digit(c)) {
      return parse_number();
    }
    return bad_json("unexpected character in JSON");
  }

  qcore::result<json_value> parse_object(std::size_t depth) {
    // text_[pos_] == '{'.
    ++pos_;
    skip_whitespace();
    json_value::object_type members;
    if (pos_ < text_.size() && text_[pos_] == '}') {
      ++pos_;
      return qcore::result<json_value>::ok(json_value::object(std::move(members)));
    }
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
        return qcore::result<json_value>::err(key.error());
      }
      for (const auto& member : members) {
        if (member.first == key.value()) {
          return bad_json("duplicate key '" + key.value() + "'");
        }
      }
      skip_whitespace();
      if (pos_ >= text_.size() || text_[pos_] != ':') {
        return bad_json("expected ':' after object key");
      }
      ++pos_;
      qcore::result<json_value> value = parse_value(depth + 1);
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
        return qcore::result<json_value>::ok(json_value::object(std::move(members)));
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

  qcore::result<json_value> parse_number() {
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
    // The grammar above was validated, so strtod must consume the token;
    // only a non-finite result (e.g. 1e999) is still a failure. An
    // underflowing value (e.g. 1e-999) stays finite and is accepted.
    const std::string token(text_.substr(start, pos_ - start));
    char* end = nullptr;
    const double value = std::strtod(token.c_str(), &end);
    if (end != token.c_str() + token.size()) {
      return bad_json("invalid number");
    }
    if (!std::isfinite(value)) {
      return bad_json("number out of range");
    }
    return qcore::result<json_value>::ok(json_value::number(value));
  }

  std::string_view text_;
  std::size_t pos_ = 0;
};

}  // namespace

// ---------------------------------------------------------------------------
// Payload validators (§6.2 step 6 / §6.3, Wave 2 item 3) — the free
// functions declared in bridge.hpp, defined here at qcore::host scope
// (NOT in the anonymous namespace above: host.cpp and the tests call
// them by their qualified names). Each is a pure predicate over an
// envelope-validated payload (always an object by step 4; the is_object
// checks below are defensive, for direct callers).
// ---------------------------------------------------------------------------

bool validate_empty_payload(const json_value& payload) {
  return payload.is_object() && payload.as_object().empty();
}

bool validate_confirm_true(const json_value& payload) {
  // Exactly {"confirm": true}: missing, non-boolean, false, or any extra
  // field fails.
  if (!payload.is_object() || payload.as_object().size() != 1) {
    return false;
  }
  const json_value* confirm = payload.find("confirm");
  return confirm != nullptr && confirm->is_boolean() &&
         confirm->as_boolean();
}

bool validate_fullscreen_payload(const json_value& payload) {
  // Exactly {"fullscreen": <bool>}: missing, non-boolean, or any extra
  // field fails; true and false are both valid.
  if (!payload.is_object() || payload.as_object().size() != 1) {
    return false;
  }
  const json_value* field = payload.find("fullscreen");
  return field != nullptr && field->is_boolean();
}

// ---------------------------------------------------------------------------
// json_value
// ---------------------------------------------------------------------------

json_value::json_value() = default;

json_value json_value::boolean(bool value) {
  json_value result;
  result.kind_ = kind::boolean;
  result.boolean_ = value;
  return result;
}

json_value json_value::number(double value) {
  json_value result;
  result.kind_ = kind::number;
  result.number_ = value;
  return result;
}

json_value json_value::integer(std::int64_t value) {
  return number(static_cast<double>(value));
}

json_value json_value::unsigned_integer(std::uint64_t value) {
  return number(static_cast<double>(value));
}

json_value json_value::string(std::string value) {
  json_value result;
  result.kind_ = kind::string;
  result.string_ = std::move(value);
  return result;
}

json_value json_value::object(object_type value) {
  json_value result;
  result.kind_ = kind::object;
  result.object_ = std::move(value);
  return result;
}

bool json_value::as_boolean() const {
  assert(kind_ == kind::boolean);
  return boolean_;
}

double json_value::as_number() const {
  assert(kind_ == kind::number);
  return number_;
}

const std::string& json_value::as_string() const {
  assert(kind_ == kind::string);
  return string_;
}

const json_value::object_type& json_value::as_object() const {
  assert(kind_ == kind::object);
  return object_;
}

const json_value* json_value::find(std::string_view key) const {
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

std::string json_value::to_string() const {
  switch (kind_) {
    case kind::null:
      return "null";
    case kind::boolean:
      return boolean_ ? "true" : "false";
    case kind::number:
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
  }
  return "null";  // Unreachable: every kind is handled above.
}

// ---------------------------------------------------------------------------
// parse_json
// ---------------------------------------------------------------------------

qcore::result<json_value> parse_json(const std::string& text) {
  json_parser parser(text);
  return parser.parse();
}

// ---------------------------------------------------------------------------
// bridge
// ---------------------------------------------------------------------------

bridge::bridge(qcore::logging::logger* logger) : logger_(logger) {}

qcore::result<void> bridge::register_handler(std::string type, handler fn) {
  return register_handler(std::move(type), std::move(fn),
                          payload_validator{});
}

qcore::result<void> bridge::register_handler(std::string type, handler fn,
                                             payload_validator validator) {
  if (type.empty()) {
    return qcore::result<void>::err(bridge_error("type must not be empty"));
  }
  if (!fn) {
    return qcore::result<void>::err(bridge_error("handler must not be empty"));
  }
  if (handlers_.find(type) != handlers_.end()) {
    return qcore::result<void>::err(
        bridge_error("handler already registered for type '" + type + "'"));
  }
  // Store the validator BEFORE moving `type` into handlers_: the key is
  // moved-from after that emplace. An empty validator stores nothing —
  // the type then has no step-6 check, exactly like the 2-argument
  // overload.
  if (validator) {
    validators_.emplace(type, std::move(validator));
  }
  handlers_.emplace(std::move(type), std::move(fn));
  return qcore::result<void>::ok();
}

qcore::result<std::string> bridge::handle_incoming(const std::string& raw) {
  // Step 2 — size: oversize messages are dropped, no response string.
  if (raw.size() > kMaxMessageBytes) {
    log_rejected(logger_, "message_too_large", "", raw.size());
    return qcore::result<std::string>::err(bridge_error(
        "message_too_large: message is " + std::to_string(raw.size()) +
        " bytes, exceeds the 65536 byte limit"));
  }

  // Step 3 — strict JSON parse. The id is unknowable when parsing failed,
  // so the error response carries id "".
  qcore::result<json_value> parsed = parse_json(raw);
  if (!parsed.has_value()) {
    log_rejected(logger_, "bad_json", "", raw.size());
    return qcore::result<std::string>::ok(
        error_response_json("", message_error{"bad_json", parsed.error().message})
            .to_string());
  }
  const json_value& top = parsed.value();
  const std::string echo_id = echo_id_for(top);

  // Steps 4-7 failures return ok() holding an error response.
  auto fail = [&](const std::string& code, const std::string& message) {
    log_rejected(logger_, code, echo_id, raw.size());
    return qcore::result<std::string>::ok(
        error_response_json(echo_id, message_error{code, message}).to_string());
  };

  // Step 4 — envelope, checked in order: v, id, type, payload, then
  // unknown top-level fields. First failure wins.
  if (!top.is_object()) {
    return fail("bad_envelope", "bad_envelope: top-level value must be an object");
  }
  const json_value* version = top.find("v");
  if (version == nullptr || !version->is_number()) {
    return fail("bad_envelope", "bad_envelope: missing or invalid 'v'");
  }
  if (version->as_number() != 1.0) {
    return fail("unsupported_version",
                "unsupported_version: protocol version " +
                    json_value::number(version->as_number()).to_string() +
                    " is not supported");
  }
  const json_value* id = top.find("id");
  if (id == nullptr || !id->is_string() || id->as_string().empty() ||
      id->as_string().size() > kMaxMessageIdLength) {
    return fail("bad_envelope", "bad_envelope: missing or invalid 'id'");
  }
  const std::string& id_text = id->as_string();
  const json_value* type = top.find("type");
  if (type == nullptr || !type->is_string() || type->as_string().empty()) {
    return fail("bad_envelope", "bad_envelope: missing or invalid 'type'");
  }
  const std::string& type_text = type->as_string();
  const json_value* payload = top.find("payload");
  if (payload == nullptr || !payload->is_object()) {
    return fail("bad_envelope", "bad_envelope: missing or invalid 'payload'");
  }
  for (const auto& member : top.as_object()) {
    if (member.first != "v" && member.first != "id" && member.first != "type" &&
        member.first != "payload") {
      return fail("unexpected_field",
                  "unexpected_field: top-level field '" + member.first +
                      "' is not allowed");
    }
  }

  // Step 5 — type allowlist: exact match against registered handlers.
  const auto handler_it = handlers_.find(type_text);
  if (handler_it == handlers_.end()) {
    return fail("unknown_type",
                "unknown_type: type '" + type_text + "' is not registered");
  }

  // Step 6 — payload schema: the type's registered validator, if any.
  // A validator failure is code "bad_payload" and the handler NEVER runs
  // (Wave 2 item 3 — the old Step 3 gap #1, where a handler could only
  // return an error that step 7 mapped to "handler_failed", is gone:
  // payload validation lives here, not in handler bodies). A type with
  // no validator has no step-6 check.
  const auto validator_it = validators_.find(type_text);
  if (validator_it != validators_.end() &&
      !validator_it->second(*payload)) {
    return fail("bad_payload",
                "bad_payload: payload is invalid for type '" + type_text +
                    "'");
  }

  // Step 7 — dispatch. A handler error becomes "handler_failed" with the
  // handler's own message; a handler result becomes the response `result`.
  qcore::result<json_value> dispatched = handler_it->second(*payload);
  if (!dispatched.has_value()) {
    return fail("handler_failed", dispatched.error().message);
  }
  log_handled(logger_, type_text, id_text, raw.size());
  return qcore::result<std::string>::ok(
      success_response_json(id_text, dispatched.value()).to_string());
}

qcore::result<std::string> bridge::handle_incoming(
    const security_policy& policy, std::string_view origin,
    const std::string& raw) {
  // Step 1 — origin: anything other than the policy's mapped host origin
  // is dropped before parsing, no response string.
  if (origin != mapped_origin(policy)) {
    log_rejected(logger_, "bad_origin", "", raw.size());
    return qcore::result<std::string>::err(
        bridge_error("bad_origin: origin '" + std::string(origin) +
                     "' is not allowed"));
  }
  return handle_incoming(raw);
}

qcore::result<std::string> bridge::handle_incoming(std::string_view origin,
                                                   const std::string& raw) {
  // The default policy (allowed_host kDefaultAllowedHost). Callers with
  // an overridden allowed_host use the policy overload above.
  return handle_incoming(security_policy{}, origin, raw);
}

std::string bridge::make_event(const std::string& type, const json_value& payload) {
  json_value::object_type root;
  root.emplace_back("v", json_value::integer(1));
  root.emplace_back("type", json_value::string(type));
  root.emplace_back("payload", payload);
  return json_value::object(std::move(root)).to_string();
}

qcore::result<void> bridge::register_builtin_handlers() {
  // The builtins use the same validator hook as every other handler
  // (Wave 2 item 3): validate_empty_payload at step 6, so a non-empty
  // payload is code "bad_payload" and the handler never runs.
  qcore::result<void> registered = register_handler(
      "host.ping",
      [](const json_value&) {
        json_value::object_type members;
        members.emplace_back("pong", json_value::boolean(true));
        return qcore::result<json_value>::ok(json_value::object(std::move(members)));
      },
      validate_empty_payload);
  if (!registered.has_value()) {
    return registered;
  }
  registered = register_handler(
      "host.get_version",
      [](const json_value&) {
        json_value::object_type members;
        members.emplace_back("version", json_value::string(qcore::version_string()));
        members.emplace_back("commit", json_value::string(qcore::git_commit()));
        members.emplace_back("webview2_sdk",
                             json_value::string(std::string(kWebView2SdkVersion)));
        return qcore::result<json_value>::ok(json_value::object(std::move(members)));
      },
      validate_empty_payload);
  if (!registered.has_value()) {
    return registered;
  }
  return register_handler(
      "host.get_memory",
      [](const json_value&) {
        qcore::result<memory_snapshot> memory = qcore::current_process_memory();
        if (!memory.has_value()) {
          return qcore::result<json_value>::err(memory.error());
        }
        const memory_snapshot& snapshot = memory.value();
        json_value::object_type members;
        members.emplace_back("working_set_bytes",
                             json_value::unsigned_integer(snapshot.working_set_bytes));
        members.emplace_back("private_bytes",
                             json_value::unsigned_integer(snapshot.private_bytes));
        members.emplace_back("peak_working_set_bytes",
                             json_value::unsigned_integer(snapshot.peak_working_set_bytes));
        return qcore::result<json_value>::ok(json_value::object(std::move(members)));
      },
      validate_empty_payload);
}

}  // namespace qcore::host
