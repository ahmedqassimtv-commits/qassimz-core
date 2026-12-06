// GTest suite for qcore::host::bridge — the structured messaging protocol
// v1 (Phase 03, Step 2). Pins the validation pipeline (§6.2), the error
// codes, the response shapes, the dispatcher and the builtin handlers.
#include "gtest/gtest.h"

#include <cstddef>
#include <stdexcept>
#include <string>
#include <vector>

#include "qcore/build_info.hpp"
#include "qcore/host/bridge.hpp"
#include "qcore/host/security.hpp"
#include "qcore/version.hpp"

namespace {

using qcore::host::bridge;
using qcore::host::json_value;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

// Parses `text` and returns the value; the test fails if parsing fails.
json_value MustParse(const std::string& text) {
  const auto parsed = qcore::host::parse_json(text);
  EXPECT_TRUE(parsed.has_value()) << "failed to parse: " << text;
  if (!parsed.has_value()) {
    return json_value{};
  }
  return parsed.value();
}

// Extracts the error.code from an error-response JSON string.
std::string ErrorCodeOf(const std::string& response) {
  const json_value parsed = MustParse(response);
  const json_value* error = parsed.find("error");
  EXPECT_NE(error, nullptr) << "response has no error object: " << response;
  if (error == nullptr) {
    return "<no error>";
  }
  const json_value* code = error->find("code");
  EXPECT_NE(code, nullptr) << "error object has no code: " << response;
  if (code == nullptr) {
    return "<no code>";
  }
  return code->as_string();
}

// Extracts the echoed id from a response JSON string.
std::string ResponseIdOf(const std::string& response) {
  const json_value parsed = MustParse(response);
  const json_value* id = parsed.find("id");
  EXPECT_NE(id, nullptr) << "response has no id: " << response;
  if (id == nullptr) {
    return "<no id>";
  }
  return id->as_string();
}

// Extracts the ok flag from a response JSON string.
bool ResponseOkOf(const std::string& response) {
  const json_value parsed = MustParse(response);
  const json_value* ok = parsed.find("ok");
  EXPECT_NE(ok, nullptr) << "response has no ok: " << response;
  if (ok == nullptr) {
    return false;
  }
  return ok->as_boolean();
}

// Extracts the protocol version from a response JSON string.
double ResponseVersionOf(const std::string& response) {
  const json_value parsed = MustParse(response);
  const json_value* v = parsed.find("v");
  EXPECT_NE(v, nullptr) << "response has no v: " << response;
  if (v == nullptr) {
    return -1.0;
  }
  return v->as_number();
}

// Asserts that `response` is an error response with the given code and id,
// and that its protocol version is 1.
void ExpectErrorResponse(const std::string& response, const std::string& code,
                         const std::string& id) {
  EXPECT_DOUBLE_EQ(ResponseVersionOf(response), 1.0);
  EXPECT_EQ(ResponseIdOf(response), id);
  EXPECT_FALSE(ResponseOkOf(response));
  EXPECT_EQ(ErrorCodeOf(response), code);
}

// Builds a request JSON string from its envelope fields. `payload` is
// inserted verbatim, so tests can pass malformed payloads too.
std::string Request(const std::string& id, const std::string& type,
                    const std::string& payload) {
  return "{\"v\":1,\"id\":\"" + id + "\",\"type\":\"" + type +
         "\",\"payload\":" + payload + "}";
}

// A bridge with the Step 2 builtin handlers registered.
bridge BuiltinBridge() {
  bridge b;
  const auto registered = b.register_builtin_handlers();
  EXPECT_TRUE(registered.has_value());
  return b;
}

// Sends `raw` to `b` and returns the response string; the test fails if
// handle_incoming() itself returns err() (i.e. the message was dropped).
std::string MustHandle(bridge& b, const std::string& raw) {
  const auto result = b.handle_incoming(raw);
  EXPECT_TRUE(result.has_value()) << "message was dropped: " << raw;
  if (!result.has_value()) {
    return "";
  }
  return result.value();
}

// Builds a chain of `nested` objects: nested times `{"a":` then `null`
// then the closing braces. The root object is depth 0 and each nested
// object adds 1, so the innermost `null` sits at depth `nested`.
std::string NestedJson(std::size_t nested) {
  std::string text;
  for (std::size_t i = 0; i < nested; ++i) {
    text += "{\"a\":";
  }
  text += "null";
  for (std::size_t i = 0; i < nested; ++i) {
    text += "}";
  }
  return text;
}

// ---------------------------------------------------------------------------
// Response shape and field order
// ---------------------------------------------------------------------------

TEST(BridgeResponse, PingResponseIsExactString) {
  bridge b = BuiltinBridge();
  const std::string response =
      MustHandle(b, Request("req-1", "host.ping", "{}"));
  // Field order is pinned: v, id, ok, result.
  EXPECT_EQ(response,
            "{\"v\":1,\"id\":\"req-1\",\"ok\":true,\"result\":{\"pong\":true}}");
}

TEST(BridgeResponse, ErrorResponseFieldOrder) {
  bridge b = BuiltinBridge();
  const std::string response =
      MustHandle(b, Request("req-9", "host.nope", "{}"));
  // v, id, ok, error{code,message} — the message text is free-form, so
  // only the prefix up to the message value is pinned exactly.
  const std::string prefix =
      "{\"v\":1,\"id\":\"req-9\",\"ok\":false,\"error\":{\"code\":"
      "\"unknown_type\",\"message\":\"";
  EXPECT_EQ(response.substr(0, prefix.size()), prefix);
  EXPECT_EQ(ErrorCodeOf(response), "unknown_type");
}

TEST(BridgeResponse, ResponseIdEchoesRequestId) {
  bridge b = BuiltinBridge();
  const std::string response =
      MustHandle(b, Request("req-42", "host.ping", "{}"));
  EXPECT_EQ(ResponseIdOf(response), "req-42");
}

TEST(BridgeResponse, ErrorResponseIdEchoesValidRequestId) {
  bridge b = BuiltinBridge();
  const std::string response =
      MustHandle(b, Request("req-7", "host.nope", "{}"));
  ExpectErrorResponse(response, "unknown_type", "req-7");
}

// ---------------------------------------------------------------------------
// Drop rules: origin and size (err(), no response string)
// ---------------------------------------------------------------------------

// HOST-01: web responses carry only the fixed generic message per
// code — parser text, handler messages, echoed type/field names
// and version numbers stay in the local log.
// F-12 (Order 49 Batch 5): a throwing handler is contained as
// handler_failed with the id echoed, and a throwing validator as
// bad_payload — nothing escapes handle_incoming into the WebView
// callback. On the old code both throws propagate out of
// handle_incoming (the test process dies on the uncaught
// exception), which is the failure this test proves fixed.
TEST(BridgeError, F12_ThrowingHandlerAndValidatorAreContained) {
  bridge b = BuiltinBridge();
  ASSERT_TRUE(b.register_handler(
                  "test.throws",
                  [](const json_value&) -> qcore::result<json_value> {
                    throw std::runtime_error("handler boom");
                  })
                  .has_value());
  const auto failed =
      b.handle_incoming(Request("req-throw", "test.throws", "{}"));
  ASSERT_TRUE(failed.has_value());
  EXPECT_EQ(ErrorCodeOf(failed.value()), "handler_failed");
  EXPECT_NE(failed.value().find("\"req-throw\""), std::string::npos);
  EXPECT_EQ(failed.value().find("handler boom"), std::string::npos);

  ASSERT_TRUE(b.register_handler(
                  "test.validates",
                  [](const json_value&) {
                    return qcore::result<json_value>::ok(
                        json_value::object({}));
                  },
                  [](const json_value&) -> bool {
                    throw std::runtime_error("validator boom");
                  })
                  .has_value());
  const auto bad_payload =
      b.handle_incoming(Request("req-val", "test.validates", "{}"));
  ASSERT_TRUE(bad_payload.has_value());
  EXPECT_EQ(ErrorCodeOf(bad_payload.value()), "bad_payload");
  EXPECT_NE(bad_payload.value().find("\"req-val\""), std::string::npos);

  // The bridge is still alive and serving after both throws.
  const auto alive = b.handle_incoming(Request("req-ok", "host.ping", "{}"));
  ASSERT_TRUE(alive.has_value());
  EXPECT_NE(alive.value().find("pong"), std::string::npos);
}

TEST(BridgeError, BridgeErrorScrubsInternalDetails) {
  bridge b = BuiltinBridge();
  // Handler failure with a sensitive internal message.
  ASSERT_TRUE(b.register_handler(
                  "test.secret",
                  [](const json_value&) {
                    return qcore::result<json_value>::err(qcore::make_error(
                        qcore::errors::kInternal,
                        "db password hunter2 at C:\\secret\\path",
                        "test"));
                  })
                  .has_value());
  const auto failed = b.handle_incoming(Request("req-1", "test.secret", "{}"));
  ASSERT_TRUE(failed.has_value());
  EXPECT_EQ(ErrorCodeOf(failed.value()), "handler_failed");
  EXPECT_EQ(failed.value().find("hunter2"), std::string::npos);
  EXPECT_EQ(failed.value().find("secret"), std::string::npos);
  EXPECT_NE(failed.value().find("handler_failed: handler failed"),
            std::string::npos);

  // Unknown type: the attacker-supplied type name is not echoed.
  const auto unknown =
      b.handle_incoming(Request("req-2", "evil.injected.type", "{}"));
  ASSERT_TRUE(unknown.has_value());
  EXPECT_EQ(unknown.value().find("evil.injected"), std::string::npos);

  // Bad JSON: parser detail (offsets/expectations) is not echoed.
  const auto bad = b.handle_incoming("{not json at all,,,");
  ASSERT_TRUE(bad.has_value());
  EXPECT_EQ(ErrorCodeOf(bad.value()), "bad_json");
  EXPECT_NE(bad.value().find("bad_json: message is not valid JSON"),
            std::string::npos);
}

TEST(BridgeDrop, BadOriginReturnsErrWithBadOriginMessage) {
  bridge b = BuiltinBridge();
  const auto result = b.handle_incoming("https://evil.com",
                                        Request("req-1", "host.ping", "{}"));
  EXPECT_FALSE(result.has_value());
  EXPECT_TRUE(result.error().message.starts_with("bad_origin"))
      << result.error().message;
}

TEST(BridgeDrop, OriginWithTrailingSlashIsBadOrigin) {
  bridge b = BuiltinBridge();
  const auto result = b.handle_incoming("https://app.qassimz.local/",
                                        Request("req-1", "host.ping", "{}"));
  EXPECT_FALSE(result.has_value());
  EXPECT_TRUE(result.error().message.starts_with("bad_origin"));
}

TEST(BridgeDrop, CorrectOriginIsAccepted) {
  // HOST-04: acceptance goes through the explicit-policy overload;
  // the no-policy overload denies everything (see
  // BridgeDefaultPolicyDeniesAll).
  bridge b = BuiltinBridge();
  const qcore::host::security_policy policy;
  const auto result = b.handle_incoming(
      policy, "https://app.qassimz.local",
      Request("req-1", "host.ping", "{}"));
  EXPECT_TRUE(result.has_value());
  EXPECT_EQ(result.value(),
            "{\"v\":1,\"id\":\"req-1\",\"ok\":true,\"result\":{\"pong\":true}}");
}

// HOST-04: the overload without a security_policy denies all
// origins — including the default mapped origin it used to accept.
TEST(BridgeDrop, BridgeDefaultPolicyDeniesAll) {
  bridge b = BuiltinBridge();
  const auto result = b.handle_incoming("https://app.qassimz.local",
                                        Request("req-1", "host.ping", "{}"));
  EXPECT_FALSE(result.has_value());
  EXPECT_TRUE(result.error().message.starts_with("bad_origin"))
      << result.error().message;
}

TEST(BridgeDrop, BadOriginBeatsOversize) {
  bridge b = BuiltinBridge();
  const std::string oversize =
      Request("req-1", "host.ping", "{}") +
      std::string(qcore::host::kMaxMessageBytes, ' ');
  const auto result = b.handle_incoming("https://evil.com", oversize);
  EXPECT_FALSE(result.has_value());
  EXPECT_TRUE(result.error().message.starts_with("bad_origin"));
}

TEST(BridgeDrop, OversizeMessageReturnsErrWithMessageTooLarge) {
  bridge b = BuiltinBridge();
  // A valid-shaped message padded with whitespace past 64 KiB.
  const std::string base = Request("req-1", "host.ping", "{}");
  const std::string padded =
      base + std::string(qcore::host::kMaxMessageBytes + 1 - base.size(), ' ');
  EXPECT_GT(padded.size(), qcore::host::kMaxMessageBytes);
  const auto result = b.handle_incoming(padded);
  EXPECT_FALSE(result.has_value());
  EXPECT_TRUE(result.error().message.starts_with("message_too_large"))
      << result.error().message;
}

TEST(BridgeDrop, OversizeIdAnswersMessageTooLargeNotBadEnvelope) {
  bridge b = BuiltinBridge();
  // Size is checked before the envelope, so this oversize id must not
  // answer bad_envelope.
  const std::string raw = Request(std::string(70000, 'a'), "host.ping", "{}");
  EXPECT_GT(raw.size(), qcore::host::kMaxMessageBytes);
  const auto result = b.handle_incoming(raw);
  EXPECT_FALSE(result.has_value());
  EXPECT_TRUE(result.error().message.starts_with("message_too_large"));
}

TEST(BridgeDrop, MessageExactlyAtLimitIsNotTooLarge) {
  bridge b = BuiltinBridge();
  const std::string base = Request("req-1", "host.ping", "{}");
  const std::string padded =
      base + std::string(qcore::host::kMaxMessageBytes - base.size(), ' ');
  EXPECT_EQ(padded.size(), qcore::host::kMaxMessageBytes);
  const auto result = b.handle_incoming(padded);
  EXPECT_TRUE(result.has_value());
  EXPECT_EQ(result.value(),
            "{\"v\":1,\"id\":\"req-1\",\"ok\":true,\"result\":{\"pong\":true}}");
}

// ---------------------------------------------------------------------------
// Strict parser (via parse_json and via handle_incoming)
// ---------------------------------------------------------------------------

TEST(BridgeParser, DuplicateKeysAreBadJson) {
  const auto parsed = qcore::host::parse_json(
      "{\"v\":1,\"v\":1,\"id\":\"req-1\",\"type\":\"host.ping\",\"payload\":{}}");
  EXPECT_FALSE(parsed.has_value());
  EXPECT_TRUE(parsed.error().message.starts_with("bad_json"));

  bridge b = BuiltinBridge();
  const std::string response = MustHandle(
      b,
      "{\"v\":1,\"v\":1,\"id\":\"req-1\",\"type\":\"host.ping\",\"payload\":{}}");
  ExpectErrorResponse(response, "bad_json", "");
}

TEST(BridgeParser, DuplicateKeysInsidePayloadAreBadJson) {
  bridge b = BuiltinBridge();
  const std::string response = MustHandle(
      b, Request("req-1", "host.ping", "{\"x\":1,\"x\":2}"));
  // The document fails strict parsing, so no field — including the id — is
  // trustworthy; the error response carries an empty id (same convention as
  // the other bad_json tests in this file).
  ExpectErrorResponse(response, "bad_json", "");
}

TEST(BridgeParser, TrailingDataIsBadJson) {
  const auto parsed = qcore::host::parse_json("{\"a\":1} extra");
  EXPECT_FALSE(parsed.has_value());
  EXPECT_TRUE(parsed.error().message.starts_with("bad_json"));

  bridge b = BuiltinBridge();
  const std::string response =
      MustHandle(b, Request("req-1", "host.ping", "{}") + " {}");
  ExpectErrorResponse(response, "bad_json", "");
}

TEST(BridgeParser, TrailingWhitespaceIsAllowed) {
  bridge b = BuiltinBridge();
  const std::string response =
      MustHandle(b, Request("req-1", "host.ping", "{}") + "  \n\t");
  EXPECT_EQ(response,
            "{\"v\":1,\"id\":\"req-1\",\"ok\":true,\"result\":{\"pong\":true}}");
}

TEST(BridgeParser, MalformedJsonVariantsAreBadJson) {
  const std::vector<std::string> malformed = {
      "{\"v\":1,\"id\":\"req-1",          // unclosed string
      "{\"v\":1,}",                      // trailing comma
      "{'v':1}",                         // single quotes
      "{\"v\":01,\"id\":\"r\",\"type\":\"host.ping\",\"payload\":{}}",
      // leading-zero number
      "{\"v\":+1,\"id\":\"r\",\"type\":\"host.ping\",\"payload\":{}}",
      // bare plus
      "{\"v\":1 \"id\":\"r\"}",  // missing comma
      "",                        // empty input
      "{",                       // truncated object
  };
  for (const std::string& text : malformed) {
    const auto parsed = qcore::host::parse_json(text);
    EXPECT_FALSE(parsed.has_value()) << "parsed unexpectedly: " << text;
    if (!parsed.has_value()) {
      EXPECT_TRUE(parsed.error().message.starts_with("bad_json")) << text;
    }
  }
  bridge b = BuiltinBridge();
  const std::string response = MustHandle(b, "{\"v\":1,}");
  ExpectErrorResponse(response, "bad_json", "");
}

TEST(BridgeParser, ArraysAreBadJsonAnywhere) {
  const auto top = qcore::host::parse_json("[1,2]");
  EXPECT_FALSE(top.has_value());
  EXPECT_TRUE(top.error().message.starts_with("bad_json"));

  const auto nested = qcore::host::parse_json("{\"a\":[1]}");
  EXPECT_FALSE(nested.has_value());
  EXPECT_TRUE(nested.error().message.starts_with("bad_json"));

  bridge b = BuiltinBridge();
  const std::string response =
      MustHandle(b, Request("req-1", "host.ping", "[]"));
  // As above: a failed parse yields no trustworthy id, so the response id
  // is empty.
  ExpectErrorResponse(response, "bad_json", "");
}

TEST(BridgeParser, DepthThirtyTwoParsesButDepthThirtyThreeDoesNot) {
  const auto ok = qcore::host::parse_json(NestedJson(32));
  EXPECT_TRUE(ok.has_value());

  const auto too_deep = qcore::host::parse_json(NestedJson(33));
  EXPECT_FALSE(too_deep.has_value());
  EXPECT_TRUE(too_deep.error().message.starts_with("bad_json"));
}

TEST(BridgeParser, DepthThirtyTwoViaHandleIncomingIsBadEnvelope) {
  // It parsed, so the failure is the missing envelope, not bad_json.
  bridge b = BuiltinBridge();
  const std::string response = MustHandle(b, NestedJson(32));
  ExpectErrorResponse(response, "bad_envelope", "");
}

TEST(BridgeParser, DepthThirtyThreeViaHandleIncomingIsBadJson) {
  bridge b = BuiltinBridge();
  const std::string response = MustHandle(b, NestedJson(33));
  ExpectErrorResponse(response, "bad_json", "");
}

TEST(BridgeParser, OversizeBeatsBadJson) {
  bridge b = BuiltinBridge();
  const std::string oversize_malformed =
      std::string(qcore::host::kMaxMessageBytes + 1, 'x');
  const auto result = b.handle_incoming(oversize_malformed);
  EXPECT_FALSE(result.has_value());
  EXPECT_TRUE(result.error().message.starts_with("message_too_large"));
}

// ---------------------------------------------------------------------------
// Envelope validation
// ---------------------------------------------------------------------------

TEST(BridgeEnvelope, NonObjectTopLevelIsBadEnvelope) {
  bridge b = BuiltinBridge();
  const std::vector<std::string> non_objects = {"\"hello\"", "42", "null",
                                                "true"};
  for (const std::string& raw : non_objects) {
    const std::string response = MustHandle(b, raw);
    ExpectErrorResponse(response, "bad_envelope", "");
  }
}

TEST(BridgeEnvelope, MissingVersionIsBadEnvelope) {
  bridge b = BuiltinBridge();
  const std::string response = MustHandle(
      b, "{\"id\":\"req-1\",\"type\":\"host.ping\",\"payload\":{}}");
  ExpectErrorResponse(response, "bad_envelope", "req-1");
}

TEST(BridgeEnvelope, NonNumberVersionIsBadEnvelope) {
  bridge b = BuiltinBridge();
  const std::string response = MustHandle(
      b,
      "{\"v\":\"1\",\"id\":\"req-1\",\"type\":\"host.ping\",\"payload\":{}}");
  ExpectErrorResponse(response, "bad_envelope", "req-1");
}

TEST(BridgeEnvelope, VersionTwoIsUnsupportedVersion) {
  bridge b = BuiltinBridge();
  const std::string response = MustHandle(
      b,
      "{\"v\":2,\"id\":\"req-1\",\"type\":\"host.ping\",\"payload\":{}}");
  ExpectErrorResponse(response, "unsupported_version", "req-1");
}

TEST(BridgeEnvelope, VersionOnePointFiveIsUnsupportedVersion) {
  bridge b = BuiltinBridge();
  const std::string response = MustHandle(
      b,
      "{\"v\":1.5,\"id\":\"req-1\",\"type\":\"host.ping\",\"payload\":{}}");
  ExpectErrorResponse(response, "unsupported_version", "req-1");
}

TEST(BridgeEnvelope, VersionOnePointZeroCountsAsOne) {
  bridge b = BuiltinBridge();
  const std::string response = MustHandle(
      b,
      "{\"v\":1.0,\"id\":\"req-1\",\"type\":\"host.ping\",\"payload\":{}}");
  EXPECT_EQ(response,
            "{\"v\":1,\"id\":\"req-1\",\"ok\":true,\"result\":{\"pong\":true}}");
}

TEST(BridgeEnvelope, InvalidIdsAreBadEnvelopeWithEmptyResponseId) {
  bridge b = BuiltinBridge();
  // Missing id.
  ExpectErrorResponse(
      MustHandle(b, "{\"v\":1,\"type\":\"host.ping\",\"payload\":{}}"),
      "bad_envelope", "");
  // Non-string id.
  ExpectErrorResponse(
      MustHandle(b,
                 "{\"v\":1,\"id\":7,\"type\":\"host.ping\",\"payload\":{}}"),
      "bad_envelope", "");
  // Empty id.
  ExpectErrorResponse(MustHandle(b, Request("", "host.ping", "{}")),
                      "bad_envelope", "");
  // Id longer than 64 chars (but small enough to pass the size check).
  ExpectErrorResponse(
      MustHandle(b, Request(std::string(65, 'a'), "host.ping", "{}")),
      "bad_envelope", "");
}

TEST(BridgeEnvelope, SixtyFourCharIdIsAcceptedAndEchoed) {
  bridge b = BuiltinBridge();
  const std::string id(64, 'a');
  const std::string response = MustHandle(b, Request(id, "host.ping", "{}"));
  EXPECT_EQ(ResponseIdOf(response), id);
  EXPECT_TRUE(ResponseOkOf(response));
}

TEST(BridgeEnvelope, InvalidTypesAreBadEnvelope) {
  bridge b = BuiltinBridge();
  // Missing type.
  ExpectErrorResponse(
      MustHandle(b, "{\"v\":1,\"id\":\"req-1\",\"payload\":{}}"),
      "bad_envelope", "req-1");
  // Non-string type.
  ExpectErrorResponse(
      MustHandle(b,
                 "{\"v\":1,\"id\":\"req-1\",\"type\":3,\"payload\":{}}"),
      "bad_envelope", "req-1");
  // Empty type.
  ExpectErrorResponse(MustHandle(b, Request("req-1", "", "{}")),
                      "bad_envelope", "req-1");
}

TEST(BridgeEnvelope, InvalidPayloadsAreBadEnvelope) {
  bridge b = BuiltinBridge();
  // Missing payload.
  ExpectErrorResponse(
      MustHandle(b, "{\"v\":1,\"id\":\"req-1\",\"type\":\"host.ping\"}"),
      "bad_envelope", "req-1");
  // Non-object payload.
  ExpectErrorResponse(
      MustHandle(b, Request("req-1", "host.ping", "1")), "bad_envelope",
      "req-1");
  ExpectErrorResponse(
      MustHandle(b, Request("req-1", "host.ping", "\"x\"")), "bad_envelope",
      "req-1");
  ExpectErrorResponse(
      MustHandle(b, Request("req-1", "host.ping", "null")), "bad_envelope",
      "req-1");
}

TEST(BridgeEnvelope, UnknownTopLevelFieldIsUnexpectedField) {
  bridge b = BuiltinBridge();
  const std::string response = MustHandle(
      b,
      "{\"v\":1,\"id\":\"req-1\",\"type\":\"host.ping\",\"payload\":{},"
      "\"extra\":1}");
  ExpectErrorResponse(response, "unexpected_field", "req-1");
}

// ---------------------------------------------------------------------------
// Validation order — first failure wins
// ---------------------------------------------------------------------------

TEST(BridgeOrder, UnknownTypePlusUnknownFieldAnswersUnexpectedField) {
  bridge b = BuiltinBridge();
  const std::string response = MustHandle(
      b,
      "{\"v\":1,\"id\":\"req-1\",\"type\":\"host.nope\",\"payload\":{},"
      "\"extra\":1}");
  ExpectErrorResponse(response, "unexpected_field", "req-1");
}

TEST(BridgeOrder, VersionTwoPlusUnknownFieldAnswersUnsupportedVersion) {
  bridge b = BuiltinBridge();
  const std::string response = MustHandle(
      b,
      "{\"v\":2,\"id\":\"req-1\",\"type\":\"host.ping\",\"payload\":{},"
      "\"extra\":1}");
  ExpectErrorResponse(response, "unsupported_version", "req-1");
}

TEST(BridgeOrder, MissingVersionPlusUnknownFieldAnswersBadEnvelope) {
  bridge b = BuiltinBridge();
  const std::string response = MustHandle(
      b,
      "{\"id\":\"req-1\",\"type\":\"host.ping\",\"payload\":{},\"extra\":1}");
  ExpectErrorResponse(response, "bad_envelope", "req-1");
}

TEST(BridgeOrder, EmptyIdPlusUnknownFieldAnswersBadEnvelope) {
  bridge b = BuiltinBridge();
  const std::string response = MustHandle(
      b,
      "{\"v\":1,\"id\":\"\",\"type\":\"host.ping\",\"payload\":{},\"extra\":1}");
  ExpectErrorResponse(response, "bad_envelope", "");
}

TEST(BridgeOrder, VersionTwoPlusMissingIdAnswersUnsupportedVersion) {
  bridge b = BuiltinBridge();
  const std::string response = MustHandle(
      b, "{\"v\":2,\"type\":\"host.ping\",\"payload\":{}}");
  ExpectErrorResponse(response, "unsupported_version", "");
}

TEST(BridgeOrder, BadJsonBeatsEnvelopeErrors) {
  bridge b = BuiltinBridge();
  // Malformed JSON that would also fail the envelope if it parsed.
  const std::string response = MustHandle(b, "{\"v\":2,}");
  ExpectErrorResponse(response, "bad_json", "");
}

// ---------------------------------------------------------------------------
// Builtin handlers
// ---------------------------------------------------------------------------

TEST(BridgeBuiltins, PingReturnsPong) {
  bridge b = BuiltinBridge();
  const json_value parsed =
      MustParse(MustHandle(b, Request("req-1", "host.ping", "{}")));
  const json_value* result = parsed.find("result");
  ASSERT_NE(result, nullptr);
  const json_value* pong = result->find("pong");
  ASSERT_NE(pong, nullptr);
  EXPECT_TRUE(pong->as_boolean());
}

TEST(BridgeBuiltins, GetVersionReportsVersionCommitAndSdk) {
  bridge b = BuiltinBridge();
  const json_value parsed =
      MustParse(MustHandle(b, Request("req-1", "host.get_version", "{}")));
  const json_value* result = parsed.find("result");
  ASSERT_NE(result, nullptr);
  const json_value* version = result->find("version");
  const json_value* commit = result->find("commit");
  const json_value* sdk = result->find("webview2_sdk");
  ASSERT_NE(version, nullptr);
  ASSERT_NE(commit, nullptr);
  ASSERT_NE(sdk, nullptr);
  EXPECT_EQ(version->as_string(), qcore::version_string());
  EXPECT_EQ(commit->as_string(), qcore::git_commit());
  EXPECT_EQ(sdk->as_string(), "1.0.4370.26");
}

TEST(BridgeBuiltins, GetMemoryReportsPositiveSaneValues) {
  bridge b = BuiltinBridge();
  const json_value parsed =
      MustParse(MustHandle(b, Request("req-1", "host.get_memory", "{}")));
  const json_value* result = parsed.find("result");
  ASSERT_NE(result, nullptr);
  const json_value* working = result->find("working_set_bytes");
  const json_value* private_bytes = result->find("private_bytes");
  const json_value* peak = result->find("peak_working_set_bytes");
  ASSERT_NE(working, nullptr);
  ASSERT_NE(private_bytes, nullptr);
  ASSERT_NE(peak, nullptr);
  EXPECT_GT(working->as_number(), 0.0);
  EXPECT_GT(private_bytes->as_number(), 0.0);
  EXPECT_GE(peak->as_number(), working->as_number());
}

TEST(BridgeBuiltins, NonEmptyPayloadIsBadPayload) {
  bridge b = BuiltinBridge();
  const std::vector<std::string> builtins = {"host.ping", "host.get_version",
                                             "host.get_memory"};
  for (const std::string& type : builtins) {
    const std::string response =
        MustHandle(b, Request("req-1", type, "{\"x\":1}"));
    ExpectErrorResponse(response, "bad_payload", "req-1");
  }
}

TEST(BridgeBuiltins, ShutdownIsNotRegisteredInStepTwo) {
  bridge b = BuiltinBridge();
  const std::string response =
      MustHandle(b, Request("req-1", "host.shutdown", "{\"confirm\":true}"));
  ExpectErrorResponse(response, "unknown_type", "req-1");
}

TEST(BridgeBuiltins, UnregisteredTypeIsUnknownType) {
  bridge b = BuiltinBridge();
  const std::string response =
      MustHandle(b, Request("req-1", "host.nope", "{}"));
  ExpectErrorResponse(response, "unknown_type", "req-1");
}

TEST(BridgeBuiltins, PingWithoutBuiltinsIsUnknownType) {
  bridge b;  // no register_builtin_handlers() call
  const std::string response =
      MustHandle(b, Request("req-1", "host.ping", "{}"));
  ExpectErrorResponse(response, "unknown_type", "req-1");
}

TEST(BridgeBuiltins, RegisterBuiltinsTwiceFails) {
  bridge b;
  EXPECT_TRUE(b.register_builtin_handlers().has_value());
  // The second call hits the duplicate registration of host.ping first.
  EXPECT_FALSE(b.register_builtin_handlers().has_value());
}

// ---------------------------------------------------------------------------
// Live-handler payload validators (Wave 2, item 3 — §6.2 step 6).
//
// host::create cannot run headlessly (it needs Win32/WebView2), so the
// live handlers are reproduced here with STUB bodies that record
// invocation instead of touching a window/webview — registered with the
// SAME validators host.cpp registers (validate_confirm_true,
// validate_empty_payload, validate_fullscreen_payload). A bad payload
// must answer code "bad_payload" (not "handler_failed") and the stub
// must NOT run; a valid payload must dispatch. The host bodies add no
// further payload check, so this wiring is the whole contract.
// ---------------------------------------------------------------------------

// Records whether each live-handler stub ran (and, for set_fullscreen,
// which value it saw).
struct LiveProbe {
  bool shutdown_ran = false;
  bool reload_ran = false;
  bool fullscreen_ran = false;
  bool crash_ran = false;
  bool last_fullscreen = false;
};

// A bridge wired exactly like the host's live handlers (host.cpp), with
// stub bodies. `probe` must outlive the returned bridge.
bridge LiveBridge(LiveProbe& probe) {
  bridge b;
  EXPECT_TRUE(b.register_builtin_handlers().has_value());
  EXPECT_TRUE(
      b.register_handler(
           "host.shutdown",
           [&probe](const json_value& /*payload*/) {
             probe.shutdown_ran = true;
             return qcore::result<json_value>::ok(json_value::object(
                 {{"shutting_down", json_value::boolean(true)}}));
           },
           qcore::host::validate_confirm_true)
          .has_value());
  EXPECT_TRUE(
      b.register_handler(
           "host.reload_ui",
           [&probe](const json_value& /*payload*/) {
             probe.reload_ran = true;
             return qcore::result<json_value>::ok(json_value::object(
                 {{"reloaded", json_value::boolean(true)}}));
           },
           qcore::host::validate_empty_payload)
          .has_value());
  EXPECT_TRUE(
      b.register_handler(
           "host.set_fullscreen",
           [&probe](const json_value& payload) {
             probe.fullscreen_ran = true;
             probe.last_fullscreen =
                 payload.find("fullscreen")->as_boolean();
             return qcore::result<json_value>::ok(json_value::object(
                 {{"fullscreen",
                   json_value::boolean(probe.last_fullscreen)}}));
           },
           qcore::host::validate_fullscreen_payload)
          .has_value());
  EXPECT_TRUE(
      b.register_handler(
           "host.debug_crash_renderer",
           [&probe](const json_value& /*payload*/) {
             probe.crash_ran = true;
             return qcore::result<json_value>::ok(json_value::object(
                 {{"crashed", json_value::boolean(true)}}));
           },
           qcore::host::validate_empty_payload)
          .has_value());
  return b;
}

TEST(LivePayloads, ShutdownBadPayloadIsBadPayloadNotHandlerFailed) {
  const std::vector<std::string> bad_payloads = {
      "{}",                          // missing confirm
      "{\"confirm\":false}",        // confirm must be true
      "{\"confirm\":\"true\"}",      // non-boolean
      "{\"confirm\":1}",            // non-boolean
      "{\"confirm\":true,\"x\":1}",  // extra field
  };
  for (const std::string& payload : bad_payloads) {
    LiveProbe probe;
    bridge b = LiveBridge(probe);
    const std::string response =
        MustHandle(b, Request("req-1", "host.shutdown", payload));
    ExpectErrorResponse(response, "bad_payload", "req-1");
    EXPECT_FALSE(probe.shutdown_ran) << "handler ran for payload " << payload;
  }
}

TEST(LivePayloads, ShutdownValidPayloadDispatches) {
  LiveProbe probe;
  bridge b = LiveBridge(probe);
  const std::string response = MustHandle(
      b, Request("req-1", "host.shutdown", "{\"confirm\":true}"));
  EXPECT_TRUE(ResponseOkOf(response));
  EXPECT_TRUE(probe.shutdown_ran);
  const json_value parsed = MustParse(response);
  const json_value* result = parsed.find("result");
  ASSERT_NE(result, nullptr);
  const json_value* shutting_down = result->find("shutting_down");
  ASSERT_NE(shutting_down, nullptr);
  EXPECT_TRUE(shutting_down->as_boolean());
}

TEST(LivePayloads, ReloadUiBadPayloadIsBadPayloadNotHandlerFailed) {
  const std::vector<std::string> bad_payloads = {"{\"x\":1}",
                                                 "{\"reload\":true}"};
  for (const std::string& payload : bad_payloads) {
    LiveProbe probe;
    bridge b = LiveBridge(probe);
    const std::string response =
        MustHandle(b, Request("req-1", "host.reload_ui", payload));
    ExpectErrorResponse(response, "bad_payload", "req-1");
    EXPECT_FALSE(probe.reload_ran) << "handler ran for payload " << payload;
  }
}

TEST(LivePayloads, ReloadUiValidPayloadDispatches) {
  LiveProbe probe;
  bridge b = LiveBridge(probe);
  const std::string response =
      MustHandle(b, Request("req-1", "host.reload_ui", "{}"));
  EXPECT_TRUE(ResponseOkOf(response));
  EXPECT_TRUE(probe.reload_ran);
}

TEST(LivePayloads, SetFullscreenBadPayloadIsBadPayloadNotHandlerFailed) {
  const std::vector<std::string> bad_payloads = {
      "{}",                             // missing fullscreen
      "{\"fullscreen\":\"true\"}",      // non-boolean
      "{\"fullscreen\":1}",            // non-boolean
      "{\"fullscreen\":true,\"x\":1}",  // extra field
  };
  for (const std::string& payload : bad_payloads) {
    LiveProbe probe;
    bridge b = LiveBridge(probe);
    const std::string response =
        MustHandle(b, Request("req-1", "host.set_fullscreen", payload));
    ExpectErrorResponse(response, "bad_payload", "req-1");
    EXPECT_FALSE(probe.fullscreen_ran)
        << "handler ran for payload " << payload;
  }
}

TEST(LivePayloads, SetFullscreenValidPayloadsDispatchAndEcho) {
  for (const bool value : {true, false}) {
    LiveProbe probe;
    bridge b = LiveBridge(probe);
    const std::string payload =
        std::string("{\"fullscreen\":") + (value ? "true}" : "false}");
    const std::string response =
        MustHandle(b, Request("req-1", "host.set_fullscreen", payload));
    EXPECT_TRUE(ResponseOkOf(response)) << "payload " << payload;
    EXPECT_TRUE(probe.fullscreen_ran);
    EXPECT_EQ(probe.last_fullscreen, value);
    const json_value parsed = MustParse(response);
    const json_value* result = parsed.find("result");
    ASSERT_NE(result, nullptr);
    const json_value* fullscreen = result->find("fullscreen");
    ASSERT_NE(fullscreen, nullptr);
    EXPECT_EQ(fullscreen->as_boolean(), value);
  }
}

TEST(LivePayloads, DebugCrashBadPayloadIsBadPayloadNotHandlerFailed) {
  LiveProbe probe;
  bridge b = LiveBridge(probe);
  const std::string response = MustHandle(
      b, Request("req-1", "host.debug_crash_renderer", "{\"x\":1}"));
  ExpectErrorResponse(response, "bad_payload", "req-1");
  EXPECT_FALSE(probe.crash_ran);
}

TEST(LivePayloads, DebugCrashValidPayloadDispatches) {
  LiveProbe probe;
  bridge b = LiveBridge(probe);
  const std::string response =
      MustHandle(b, Request("req-1", "host.debug_crash_renderer", "{}"));
  EXPECT_TRUE(ResponseOkOf(response));
  EXPECT_TRUE(probe.crash_ran);
}

TEST(LivePayloads, ValidatorFunctionsArePurePredicates) {
  // Direct unit checks, including non-object payloads (the bridge only
  // ever hands them objects — step 4 guarantees it — but the predicates
  // must be safe for direct callers too).
  EXPECT_TRUE(qcore::host::validate_empty_payload(MustParse("{}")));
  EXPECT_FALSE(qcore::host::validate_empty_payload(MustParse("{\"x\":1}")));
  EXPECT_FALSE(qcore::host::validate_empty_payload(MustParse("\"x\"")));
  EXPECT_FALSE(qcore::host::validate_empty_payload(MustParse("null")));

  EXPECT_TRUE(
      qcore::host::validate_confirm_true(MustParse("{\"confirm\":true}")));
  EXPECT_FALSE(
      qcore::host::validate_confirm_true(MustParse("{\"confirm\":false}")));
  EXPECT_FALSE(
      qcore::host::validate_confirm_true(MustParse("{\"confirm\":1}")));
  EXPECT_FALSE(qcore::host::validate_confirm_true(MustParse("{}")));
  EXPECT_FALSE(qcore::host::validate_confirm_true(
      MustParse("{\"confirm\":true,\"x\":1}")));

  EXPECT_TRUE(qcore::host::validate_fullscreen_payload(
      MustParse("{\"fullscreen\":true}")));
  EXPECT_TRUE(qcore::host::validate_fullscreen_payload(
      MustParse("{\"fullscreen\":false}")));
  EXPECT_FALSE(qcore::host::validate_fullscreen_payload(MustParse("{}")));
  EXPECT_FALSE(qcore::host::validate_fullscreen_payload(
      MustParse("{\"fullscreen\":\"true\"}")));
  EXPECT_FALSE(qcore::host::validate_fullscreen_payload(
      MustParse("{\"fullscreen\":true,\"x\":1}")));
}

TEST(LivePayloads, BadPayloadBeatsHandlerError) {
  // Step 6 runs before step 7: a validator failure is bad_payload even
  // when the handler body would itself fail, and a valid payload lets
  // the handler error surface as handler_failed.
  bridge b;
  const auto registered = b.register_handler(
      "test.guarded",
      [](const json_value& /*payload*/) {
        return qcore::result<json_value>::err(
            qcore::make_error(qcore::errors::kInternal, "boom", "test"));
      },
      qcore::host::validate_empty_payload);
  EXPECT_TRUE(registered.has_value());
  ExpectErrorResponse(MustHandle(b, Request("req-1", "test.guarded",
                                            "{\"x\":1}")),
                      "bad_payload", "req-1");
  ExpectErrorResponse(
      MustHandle(b, Request("req-2", "test.guarded", "{}")),
      "handler_failed", "req-2");
}

TEST(LivePayloads, DuplicateRegistrationWithValidatorIsRejected) {
  bridge b;
  const auto first = b.register_handler(
      "test.guarded",
      [](const json_value& payload) {
        return qcore::result<json_value>::ok(payload);
      },
      qcore::host::validate_empty_payload);
  EXPECT_TRUE(first.has_value());
  const auto second = b.register_handler(
      "test.guarded",
      [](const json_value& payload) {
        return qcore::result<json_value>::ok(payload);
      },
      qcore::host::validate_empty_payload);
  EXPECT_FALSE(second.has_value());
}

TEST(LivePayloads, CustomPolicyOriginIsAcceptedByThePolicyOverload) {
  // The allowed_host is overridable (Wave 2, item 4): a policy with a
  // custom host accepts its own origin and rejects the default one —
  // through the bridge's policy overload, not just the predicates.
  qcore::host::security_policy policy;
  policy.allowed_host = "app.example.test";
  LiveProbe probe;
  bridge b = LiveBridge(probe);
  const auto accepted = b.handle_incoming(
      policy, "https://app.example.test",
      Request("req-1", "host.ping", "{}"));
  EXPECT_TRUE(accepted.has_value());
  EXPECT_EQ(accepted.value(),
            "{\"v\":1,\"id\":\"req-1\",\"ok\":true,\"result\":{\"pong\":true}}");
  const auto rejected = b.handle_incoming(
      policy, "https://app.qassimz.local",
      Request("req-1", "host.ping", "{}"));
  EXPECT_FALSE(rejected.has_value());
  EXPECT_TRUE(rejected.error().message.starts_with("bad_origin"));
  // And the no-policy overload denies even the custom origin
  // (HOST-04: deny-all without an explicit policy).
  const auto default_rejects_custom = b.handle_incoming(
      "https://app.example.test", Request("req-1", "host.ping", "{}"));
  EXPECT_FALSE(default_rejects_custom.has_value());
  EXPECT_TRUE(default_rejects_custom.error().message.starts_with("bad_origin"));
}

// ---------------------------------------------------------------------------
// Dispatcher
// ---------------------------------------------------------------------------

TEST(BridgeDispatcher, DuplicateRegistrationReturnsErr) {
  bridge b;
  const auto first = b.register_handler(
      "test.echo", [](const json_value& payload) {
        return qcore::result<json_value>::ok(payload);
      });
  EXPECT_TRUE(first.has_value());
  const auto second = b.register_handler(
      "test.echo", [](const json_value& payload) {
        return qcore::result<json_value>::ok(payload);
      });
  EXPECT_FALSE(second.has_value());
}

TEST(BridgeDispatcher, EmptyTypeRegistrationReturnsErr) {
  bridge b;
  const auto result = b.register_handler(
      "", [](const json_value& payload) {
        return qcore::result<json_value>::ok(payload);
      });
  EXPECT_FALSE(result.has_value());
}

TEST(BridgeDispatcher, EmptyHandlerRegistrationReturnsErr) {
  bridge b;
  const bridge::handler empty;
  const auto result = b.register_handler("test.empty", empty);
  EXPECT_FALSE(result.has_value());
}

TEST(BridgeDispatcher, HandlerResultBecomesResponseResult) {
  bridge b;
  const auto registered = b.register_handler(
      "test.answer", [](const json_value& /*payload*/) {
        return qcore::result<json_value>::ok(
            json_value::integer(42));
      });
  EXPECT_TRUE(registered.has_value());
  const json_value parsed =
      MustParse(MustHandle(b, Request("req-5", "test.answer", "{}")));
  const json_value* id = parsed.find("id");
  ASSERT_NE(id, nullptr);
  EXPECT_EQ(id->as_string(), "req-5");
  const json_value* result = parsed.find("result");
  ASSERT_NE(result, nullptr);
  EXPECT_DOUBLE_EQ(result->as_number(), 42.0);
}

TEST(BridgeDispatcher, HandlerReceivesPayload) {
  bridge b;
  const auto registered = b.register_handler(
      "test.echo", [](const json_value& payload) {
        return qcore::result<json_value>::ok(payload);
      });
  EXPECT_TRUE(registered.has_value());
  const json_value parsed = MustParse(
      MustHandle(b, Request("req-1", "test.echo", "{\"n\":7}")));
  const json_value* result = parsed.find("result");
  ASSERT_NE(result, nullptr);
  const json_value* n = result->find("n");
  ASSERT_NE(n, nullptr);
  EXPECT_DOUBLE_EQ(n->as_number(), 7.0);
}

TEST(BridgeDispatcher, HandlerErrorBecomesHandlerFailedResponse) {
  bridge b;
  const auto registered = b.register_handler(
      "test.boom", [](const json_value& /*payload*/) {
        return qcore::result<json_value>::err(
            qcore::make_error(qcore::errors::kInternal, "boom", "test"));
      });
  EXPECT_TRUE(registered.has_value());
  // The host does not crash; the failure becomes a structured response.
  const std::string response =
      MustHandle(b, Request("req-3", "test.boom", "{}"));
  ExpectErrorResponse(response, "handler_failed", "req-3");
}

TEST(BridgeDispatcher, TypeMatchingIsExactAndCaseSensitive) {
  bridge b;
  const auto registered = b.register_handler(
      "test.echo", [](const json_value& payload) {
        return qcore::result<json_value>::ok(payload);
      });
  EXPECT_TRUE(registered.has_value());
  ExpectErrorResponse(MustHandle(b, Request("req-1", "TEST.ECHO", "{}")),
                      "unknown_type", "req-1");
  ExpectErrorResponse(MustHandle(b, Request("req-1", "test.echo ", "{}")),
                      "unknown_type", "req-1");
}

// ---------------------------------------------------------------------------
// Events (C++ -> JS, one-way)
// ---------------------------------------------------------------------------

TEST(BridgeEvents, MakeEventHasNoIdField) {
  bridge b;
  const std::string event = b.make_event(
      "host.event.recovered",
      json_value::object({{"attempt", json_value::integer(1)}}));
  const json_value parsed = MustParse(event);
  EXPECT_EQ(parsed.find("id"), nullptr);
  const json_value* v = parsed.find("v");
  ASSERT_NE(v, nullptr);
  EXPECT_DOUBLE_EQ(v->as_number(), 1.0);
  const json_value* type = parsed.find("type");
  ASSERT_NE(type, nullptr);
  EXPECT_EQ(type->as_string(), "host.event.recovered");
  const json_value* payload = parsed.find("payload");
  ASSERT_NE(payload, nullptr);
  const json_value* attempt = payload->find("attempt");
  ASSERT_NE(attempt, nullptr);
  EXPECT_DOUBLE_EQ(attempt->as_number(), 1.0);
}

TEST(BridgeEvents, MakeEventFieldOrderIsVersionTypePayload) {
  bridge b;
  const std::string event = b.make_event(
      "host.event.recovered",
      json_value::object({{"attempt", json_value::integer(2)}}));
  EXPECT_EQ(event,
            "{\"v\":1,\"type\":\"host.event.recovered\",\"payload\":"
            "{\"attempt\":2}}");
}

// ---------------------------------------------------------------------------
// JSON value behaviour used by the protocol
// ---------------------------------------------------------------------------

TEST(BridgeJsonValue, FindReturnsNullptrForMissingKeyOrNonObject) {
  const json_value value = json_value::string("x");
  EXPECT_EQ(value.find("any"), nullptr);
  const json_value object =
      json_value::object({{"a", json_value::integer(1)}});
  EXPECT_NE(object.find("a"), nullptr);
  EXPECT_EQ(object.find("b"), nullptr);
}

TEST(BridgeJsonValue, ToStringPreservesInsertionOrder) {
  const json_value object = json_value::object(
      {{"v", json_value::integer(1)},
       {"id", json_value::string("req-1")},
       {"ok", json_value::boolean(true)}});
  EXPECT_EQ(object.to_string(),
            "{\"v\":1,\"id\":\"req-1\",\"ok\":true}");
}

}  // namespace

// D-06: the three host event types the UI consumes are produced
// as id-less events whose type names the UI matches before its
// pending-id lookup. Pin the exact names + payload fields the
// renderers read, so a rename on either side fails here.
TEST(BridgeEvents, HostEventNamesAndPayloadFieldsArePinned) {
  bridge b;
  const std::string storage = b.make_event(
      "host.storage_status",
      json_value::object({{"enabled", json_value::boolean(true)},
                          {"degraded", json_value::boolean(true)},
                          {"notes", json_value::string("cache disabled")}}));
  EXPECT_NE(storage.find("\"type\":\"host.storage_status\""),
            std::string::npos);
  EXPECT_NE(storage.find("\"degraded\":true"), std::string::npos);
  EXPECT_NE(storage.find("\"notes\":\"cache disabled\""),
            std::string::npos);
  EXPECT_EQ(storage.find("\"id\""), std::string::npos);

  const std::string worker = b.make_event(
      "host.worker_status",
      json_value::object(
          {{"enabled", json_value::boolean(true)},
           {"state", json_value::string("running")},
           {"restart_count", json_value::unsigned_integer(2)},
           {"degraded", json_value::boolean(false)},
           {"failure_reason", json_value::string("")},
           {"dropped_log_lines", json_value::unsigned_integer(3)},
           {"last_error", json_value::string("")}}));
  EXPECT_NE(worker.find("\"type\":\"host.worker_status\""),
            std::string::npos);
  EXPECT_NE(worker.find("\"dropped_log_lines\":3"), std::string::npos);
  EXPECT_EQ(worker.find("\"id\""), std::string::npos);

  const std::string degradation = b.make_event(
      "host.degradation",
      json_value::object(
          {{"reason", json_value::string("worker failed")},
           {"worker_state", json_value::string("failed")},
           {"worker_failure_reason", json_value::string("timeout")},
           {"storage_degraded", json_value::boolean(false)},
           {"storage_notes", json_value::string("")}}));
  EXPECT_NE(degradation.find("\"type\":\"host.degradation\""),
            std::string::npos);
  EXPECT_NE(degradation.find("\"reason\":\"worker failed\""),
            std::string::npos);
  EXPECT_EQ(degradation.find("\"id\""), std::string::npos);
}
