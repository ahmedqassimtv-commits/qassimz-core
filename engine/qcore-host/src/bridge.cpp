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

#include <algorithm>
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

}  // namespace

qcore::result<json_value> parse_json(const std::string& text) {
  return qcore::json::parse(text);
}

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


namespace {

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
// HOST-05: log fields are sanitized before they reach any sink —
// control characters (CR/LF above all) become '?' so a crafted
// type/id cannot forge log lines, and values are truncated.
std::string sanitize_log_field(const std::string& text) {
  std::string out;
  out.reserve(std::min<std::size_t>(text.size(), 64U));
  for (const char ch : text) {
    if (out.size() >= 64U) {
      break;
    }
    const auto uc = static_cast<unsigned char>(ch);
    out.push_back((uc < 0x20U || uc == 0x7FU) ? '?' : ch);
  }
  return out;
}

void log_handled(qcore::logging::logger* logger, const std::string& type,
                 const std::string& id, std::size_t size) {
  if (logger == nullptr) {
    return;
  }
  logger->log(qcore::logging::level::debug, "message handled", "host.bridge",
              std::vector<qcore::logging::field>{
                  {"type", sanitize_log_field(type)},
                  {"id", sanitize_log_field(id)},
                  {"size", std::to_string(size)}});
}

// HOST-01: the web side receives ONE fixed generic message per
// error code. Internal detail (parser text, handler messages,
// echoed field/type names, version numbers) goes to the local log
// only — never into the response the page can read.
std::string web_message_for(const std::string& code) {
  if (code == "bad_json") {
    return "bad_json: message is not valid JSON";
  }
  if (code == "bad_envelope") {
    return "bad_envelope: message envelope is invalid";
  }
  if (code == "unsupported_version") {
    return "unsupported_version: protocol version is not supported";
  }
  if (code == "unexpected_field") {
    return "unexpected_field: unexpected top-level field";
  }
  if (code == "unknown_type") {
    return "unknown_type: message type is not registered";
  }
  if (code == "bad_payload") {
    return "bad_payload: payload is invalid";
  }
  if (code == "handler_failed") {
    return "handler_failed: handler failed";
  }
  return code + ": request failed";
}

void log_rejected(qcore::logging::logger* logger, const std::string& code,
                  const std::string& id, std::size_t size,
                  const std::string& detail = {}) {
  if (logger == nullptr) {
    return;
  }
  std::vector<qcore::logging::field> fields{
      {"code", code},
      {"id", sanitize_log_field(id)},
      {"size", std::to_string(size)}};
  if (!detail.empty()) {
    fields.push_back({"detail", sanitize_log_field(detail)});
  }
  logger->log(qcore::logging::level::warning, "message rejected: " + code,
              "host.bridge", std::move(fields));
}

}  // namespace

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
    log_rejected(logger_, "bad_json", "", raw.size(), parsed.error().message);
    return qcore::result<std::string>::ok(
        error_response_json("", message_error{"bad_json", web_message_for("bad_json")})
            .to_string());
  }
  const json_value& top = parsed.value();
  const std::string echo_id = echo_id_for(top);

  // Steps 4-7 failures return ok() holding an error response.
  // HOST-01: `message` is INTERNAL detail — it is logged locally
  // and never sent to the web; the response carries the fixed
  // generic message for the code.
  auto fail = [&](const std::string& code, const std::string& message) {
    log_rejected(logger_, code, echo_id, raw.size(), message);
    return qcore::result<std::string>::ok(
        error_response_json(echo_id, message_error{code, web_message_for(code)})
            .to_string());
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
  if (validator_it != validators_.end()) {
    bool valid = false;
    try {
      valid = validator_it->second(*payload);
    } catch (...) {
      // F-12: a throwing validator cannot validate the payload —
      // bad_payload, never let it escape into the WebView callback
      // (mirrors router::dispatch, IPC-13).
      return fail("bad_payload",
                  "bad_payload: validator for type '" + type_text +
                      "' threw an exception");
    }
    if (!valid) {
      return fail("bad_payload",
                  "bad_payload: payload is invalid for type '" + type_text +
                      "'");
    }
  }

  // Step 7 — dispatch. A handler error becomes "handler_failed" with the
  // handler's own message; a handler result becomes the response `result`.
  qcore::result<json_value> dispatched =
      qcore::result<json_value>::err(bridge_error("handler not run"));
  try {
    dispatched = handler_it->second(*payload);
  } catch (...) {
    // F-12: handler exceptions are contained as handler_failed with
    // the id echoed; nothing escapes handle_incoming.
    return fail("handler_failed",
                "handler_failed: handler for type '" + type_text +
                    "' threw an exception");
  }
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
  // HOST-04: without an explicit security_policy this overload
  // denies everything. It previously fell back to the default
  // policy, silently accepting the default mapped origin for
  // callers who never configured one; callers must now pass their
  // policy to the overload above.
  static_cast<void>(origin);
  log_rejected(logger_, "bad_origin", "", raw.size(),
               "no security policy configured");
  return qcore::result<std::string>::err(
      bridge_error("bad_origin: no security policy configured"));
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
