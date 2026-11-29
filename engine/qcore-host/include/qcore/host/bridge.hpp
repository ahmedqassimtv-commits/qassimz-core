// qcore::host::bridge — structured messaging protocol v1 (Phase 3, Step 2).
//
// Pure logic, headless-testable. The JSON value type and the strict parser
// are built from scratch in bridge.cpp — NO new JSON dependency. The
// protocol needs objects/strings/numbers/booleans/null only; arrays are NOT
// part of the protocol and the parser rejects them as bad_json.
//
// Validation pipeline (§6.2, in order — first failure wins):
//   1. Origin: enforced by the caller (the Step 3 WebView2 adapter) or by
//      the two-argument handle_incoming() overload below. Anything else is
//      dropped before parsing -> err() with code "bad_origin".
//   2. Size: raw message <= 64 KiB, else dropped -> err() "message_too_large".
//   3. JSON: strict parse (no duplicate keys, no trailing data, depth <= 32).
//   4. Envelope: `v` must be 1; `id` a non-empty string <= 64 chars; `type`
//      a non-empty string; `payload` must be an object; unknown top-level
//      fields are rejected. (Checked in that order: v, id, type, payload,
//      then unknown fields.)
//   5. Type allowlist: exact match against the registered handlers.
//   6. Payload schema: per-type validation (required fields, types, ranges).
//   7. Dispatch: the handler runs; its result becomes the response `result`,
//      its error becomes the response `error`.
//
// How failures are reported: steps 1-2 DROP the message — handle_incoming()
// returns err() (qcore::error, category "host.bridge", message starting with
// the protocol error code, e.g. "bad_origin: ...") and NO response string is
// produced. Steps 3-7 return ok() holding an ERROR RESPONSE JSON:
//   {"v":1,"id":"<echoed or empty>","ok":false,"error":{"code":"...","message":"..."}}
// The response echoes the request id whenever the id itself is a valid
// non-empty string of <= 64 chars; otherwise the response id is "".
// A handler returning err() produces code "handler_failed".
//
// Error codes (fixed set, v1): bad_origin, message_too_large, bad_json,
// unsupported_version, bad_envelope, unexpected_field, unknown_type,
// bad_payload, handler_failed, timeout (client-side only — never produced
// here).
//
// Message logs (when a logger is attached) carry type + id + size ONLY —
// never payload contents (§3.1).
//
// Handlers registered in Step 2 (no window/webview needed):
//   host.ping        {} -> {"pong": true}
//   host.get_version {} -> {"version": <qcore::version_string()>,
//                          "commit": <qcore::git_commit()>,
//                          "webview2_sdk": "1.0.4370.26"}
//   host.get_memory  {} -> {"working_set_bytes": N, "private_bytes": N,
//                          "peak_working_set_bytes": N}
// These three require an EMPTY object payload; any payload field is
// bad_payload. Handlers needing the window/webview/host (host.shutdown,
// host.reload_ui, host.set_fullscreen, host.debug_crash_renderer) are wired
// in Step 3 — they stay UNREGISTERED in Step 2, so they answer unknown_type
// (correct per the plan: the type is simply not registered yet).
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/logging.hpp"
#include "qcore/result.hpp"

namespace qcore::host {

// Protocol constants (§6).
inline constexpr std::uint32_t kProtocolVersion = 1;
// The product is computed in std::size_t (64ULL * 1024ULL = 65536): the
// multiplication must happen in the wide type, not be widened from `int`
// afterwards (bugprone-implicit-widening-of-multiplication-result).
inline constexpr std::size_t kMaxMessageBytes = 64ULL * 1024ULL;  // 64 KiB (§6.2 step 2)
inline constexpr std::size_t kMaxMessageIdLength = 64;      // (§6.2 step 4)
inline constexpr std::size_t kMaxJsonDepth = 32;            // (§5.3)

// Minimal JSON value: objects/strings/numbers/booleans/null only.
class json_value {
 public:
// Fixed uint8_t base (performance-enum-size): the five kinds fit in one
// byte; the default `int` base would waste three bytes per stored value.
  enum class kind : std::uint8_t { null, boolean, number, string, object };

  // Insertion-ordered object: lookup is linear (protocol objects are tiny),
  // and order is preserved so serialization is deterministic.
  // Named `object_type` (not `object`): the static factory below is named
  // `object()`, and a type alias and a static function cannot share a name
  // in the same class scope.
  using object_type = std::vector<std::pair<std::string, json_value>>;

  json_value();  // null

  static json_value boolean(bool value);
  static json_value number(double value);
  static json_value integer(std::int64_t value);
  static json_value unsigned_integer(std::uint64_t value);
  static json_value string(std::string value);
  static json_value object(object_type value);

  // Named `kind_of()` (not `kind()`): the nested enum is named `kind`, and
  // a member function cannot share its name.
  kind kind_of() const { return kind_; }
  bool is_null() const { return kind_ == kind::null; }
  bool is_boolean() const { return kind_ == kind::boolean; }
  bool is_number() const { return kind_ == kind::number; }
  bool is_string() const { return kind_ == kind::string; }
  bool is_object() const { return kind_ == kind::object; }

  // Accessors assert the kind in debug builds (like qcore::result::value()).
  bool as_boolean() const;
  double as_number() const;
  const std::string& as_string() const;
  const object_type& as_object() const;

  // Finds `key` in an object value; nullptr when absent or not an object.
  const json_value* find(std::string_view key) const;

  // Serializes to compact JSON (no whitespace). Object field order is
  // insertion order; strings are escaped per JSON; integral numbers print
  // without a fraction.
  std::string to_string() const;

 private:
  kind kind_ = kind::null;
  bool boolean_ = false;
  double number_ = 0.0;
  std::string string_;
  object_type object_;
};

// Strict JSON parser (bridge.cpp): duplicate keys rejected, trailing data
// rejected, depth capped at kMaxJsonDepth, arrays rejected. On failure the
// error message starts with "bad_json: ".
qcore::result<json_value> parse_json(const std::string& text);

struct message_envelope {
  std::uint32_t version = 0;
  std::string id;
  std::string type;
  json_value payload;  // always an object after validation
};

struct message_error {
  std::string code;
  std::string message;
};

// False positive (bugprone-exception-escape): the implicitly-defined
// destructor only destroys a std::map (elements are std::string and
// std::function, both noexcept-destructible; the allocator destroy /
// deallocate calls are noexcept) and a raw non-owning pointer. libstdc++
// marks the whole chain noexcept (_Rb_tree::~_Rb_tree is _GLIBCXX_NOEXCEPT);
// the MSVC-STL trace clang-tidy follows is a destructor that is not
// noexcept-MARKED but cannot actually throw for std::allocator.
// NOLINTNEXTLINE(bugprone-exception-escape)
class bridge {
 public:
  using handler =
      std::function<qcore::result<json_value>(const json_value& payload)>;

  // `logger` is non-owning and may be null (no logging then). When set,
  // logs carry type + id + size only, never payload contents.
  explicit bridge(qcore::logging::logger* logger = nullptr);

  // Registers an exact-match handler type. Duplicate registration, an empty
  // type, or an empty handler returns err() (kInvalidArgument).
  qcore::result<void> register_handler(std::string type, handler fn);

  // Validates + dispatches one raw JS message and returns the response JSON
  // (success or error response). Origin is assumed already checked by the
  // caller (the Step 3 WebView2 adapter). Steps 1-2 failures (origin/size)
  // cannot apply here; steps 3-7 failures still return ok() with an error
  // response — see the header comment.
  qcore::result<std::string> handle_incoming(const std::string& raw);

  // Same as above, but step 1 (origin) is enforced here: `origin` must
  // equal the mapped host origin. A bad origin drops the message and
  // returns err() with code "bad_origin" (no response string).
  // `origin` is a string_view (not a second const std::string&): it is
  // only compared, never stored — and two adjacent string parameters
  // would be easily swappable.
  qcore::result<std::string> handle_incoming(std::string_view origin,
                                             const std::string& raw);

  // Builds a one-way C++ -> JS event: {"v":1,"type":...,"payload":...}
  // (no `id`). `payload` must be an object.
  std::string make_event(const std::string& type, const json_value& payload);

  // Registers the v1 handlers that need no window/webview: host.ping,
  // host.get_version, host.get_memory. Safe to call once; a second call
  // returns the duplicate-registration error for the first type and stops.
  qcore::result<void> register_builtin_handlers();

 private:
  qcore::logging::logger* logger_;
  std::map<std::string, handler> handlers_;
};

}  // namespace qcore::host
