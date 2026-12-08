// qcore::json — minimal strict JSON (Phase 05 PR 3).
//
// Extracted from qcore-host's bridge protocol v1 so storage and host share
// one implementation (Instinct pin: shared internal target, never a copy).
// The value model is deliberately small: objects/strings/numbers/booleans/
// null only — arrays are rejected by the parser (settings documents and
// bridge messages need no arrays in v1; the rejection is loud, never a
// silent mis-parse). Duplicate keys and trailing data are rejected; depth
// is capped at kMaxJsonDepth. Pure C++20 header.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qcore/result.hpp"

namespace qcore::json {

inline constexpr std::size_t kMaxJsonDepth = 32;

// Minimal JSON value: objects/strings/numbers/booleans/null only.
class value {
 public:
  // Fixed uint8_t base (performance-enum-size): the five kinds fit in one
  // byte; the default `int` base would waste three bytes per stored value.
  enum class kind : std::uint8_t { null, boolean, number, string, object, array };

  // Insertion-ordered object: lookup is linear (protocol objects are tiny),
  // and order is preserved so serialization is deterministic.
  // Named `object_type` (not `object`): the static factory below is named
  // `object()`, and a type alias and a static function cannot share a name
  // in the same class scope.
  using object_type = std::vector<std::pair<std::string, value>>;
  using array_type = std::vector<value>;

  value();  // null

  static value boolean(bool v);
  static value number(double v);
  static value integer(std::int64_t v);
  static value unsigned_integer(std::uint64_t v);
  static value string(std::string v);
  static value object(object_type v);
  static value array(array_type v);

  // Named `kind_of()` (not `kind()`): the nested enum is named `kind`, and
  // a member function cannot share its name.
  kind kind_of() const { return kind_; }
  bool is_null() const { return kind_ == kind::null; }
  bool is_boolean() const { return kind_ == kind::boolean; }
  bool is_number() const { return kind_ == kind::number; }
  bool is_string() const { return kind_ == kind::string; }
  bool is_object() const { return kind_ == kind::object; }
  bool is_array() const { return kind_ == kind::array; }

  // Accessors verify the kind via QCORE_VERIFY in every build (like
  // qcore::result::value()): a wrong-kind access aborts, never UB.
  bool as_boolean() const;
  double as_number() const;
  const std::string& as_string() const;
  const object_type& as_object() const;
  const array_type& as_array() const;

  // Finds `key` in an object value; nullptr when absent or not an object.
  const value* find(std::string_view key) const;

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
  array_type array_;
};

struct parse_options {
  // Default false keeps the strict v1 bridge/settings contract where arrays
  // are rejected with "bad_json: arrays are not supported". Pass true for
  // formats that require JSON arrays (e.g. color presets, OTIO, .fcproj).
  bool allow_arrays = false;
};

// Strict JSON parser: duplicate keys rejected, trailing data rejected,
// depth capped at kMaxJsonDepth, arrays rejected by default (see
// parse_options). On failure the error message starts with "bad_json: ".
qcore::result<value> parse(const std::string& text);
qcore::result<value> parse(const std::string& text, parse_options options);

}  // namespace qcore::json
