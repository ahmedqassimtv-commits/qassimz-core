// qcore::project::property — the typed property model (ORDER 65 item 2,
// Stage C). No file I/O, no JSON, no UI.
//
// The unit of the model is the property: a stable id, a definition (control
// type, bounds, units, time-varying flag) and a typed value. A project file
// states exactly those fields per parameter, which is why one mechanism serves
// project parameters, export settings and sequence presets.
#pragma once

#include <compare>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "qcore/project/errors.hpp"
#include "qcore/result.hpp"

namespace qcore::project {

// A property's stable identity: the parameter id a file states for it. The
// values are data observed in a project file, not a closed enumeration.
struct property_id {
  std::uint32_t value = 0;

  auto operator<=>(const property_id& other) const = default;
};

struct point2 {
  double x = 0.0;
  double y = 0.0;

  bool operator==(const point2& other) const = default;
};

struct colour4 {
  double r = 0.0;
  double g = 0.0;
  double b = 0.0;
  double a = 1.0;

  bool operator==(const colour4& other) const = default;
};

// A binary value: the bytes exactly as the file holds them, and the hash the
// file states for them, kept verbatim. Nothing in this module decodes a blob
// or recomputes its hash; a class that claims the blob is what decodes it.
struct blob_value {
  std::vector<std::uint8_t> bytes;
  std::string hash;

  bool operator==(const blob_value& other) const = default;
};

enum class value_kind : std::uint8_t {
  none = 0,
  boolean = 1,
  integer = 2,
  real = 3,
  text = 4,
  point = 5,
  colour = 6,
  blob = 7,
};

// A property's value. One of the eight kinds above; `none` is a property a
// file declared but left without a value, which is different from a value of
// zero.
//
// The accessors verify the kind and abort on a wrong one, the way
// qcore::json::value does: asking for as_real() on a text property is a
// programmer error, not a recoverable one, so callers check kind() first.
class property_value {
 public:
  property_value() = default;

  [[nodiscard]] static property_value boolean(bool value);
  [[nodiscard]] static property_value integer(std::int64_t value);
  [[nodiscard]] static property_value real(double value);
  [[nodiscard]] static property_value text(std::string value);
  [[nodiscard]] static property_value point(point2 value);
  [[nodiscard]] static property_value colour(colour4 value);
  [[nodiscard]] static property_value blob(blob_value value);

  [[nodiscard]] value_kind kind() const noexcept;
  [[nodiscard]] bool is_none() const noexcept;

  [[nodiscard]] bool as_boolean() const;
  [[nodiscard]] std::int64_t as_integer() const;
  [[nodiscard]] double as_real() const;
  [[nodiscard]] const std::string& as_text() const;
  [[nodiscard]] point2 as_point() const;
  [[nodiscard]] colour4 as_colour() const;
  [[nodiscard]] const blob_value& as_blob() const;

  bool operator==(const property_value& other) const = default;

 private:
  using storage_type =
      std::variant<std::monostate, bool, std::int64_t, double, std::string,
                   point2, colour4, blob_value>;

  explicit property_value(storage_type storage);

  storage_type storage_;
};

// The bounds a definition states for a value. A bound that is absent is not
// the same as a bound of zero: a file may state one, both or neither.
struct property_bounds {
  double lower = 0.0;
  double upper = 0.0;
  bool has_lower = false;
  bool has_upper = false;

  bool operator==(const property_bounds& other) const = default;
};

// What a file says about a property, apart from its value.
struct property_def {
  property_id id{};
  // The file's own control-type number. The set of values a project file uses
  // is not documented anywhere this repository can cite, so this is kept as
  // the number the file stated rather than mapped onto a guessed enumeration.
  std::uint32_t control = 0;
  property_bounds bounds{};
  std::string units;
  bool time_varying = false;

  bool operator==(const property_def& other) const = default;
};

// A set of properties, iterated in ascending property_id order.
//
// The order is a property of the set, not of the insertion sequence: two sets
// built from the same properties, in any order, iterate identically. That is
// what makes a written file and a read file comparable without sorting at
// every call site.
class property_set {  // NOLINT(bugprone-exception-escape) -- the implicit default constructor allocates its std::map, so it can throw; it is treated as noexcept because the MSVC STL marks that constructor noexcept, so a bad_alloc here would terminate, and the pinned 22.1.8 reports exactly that path as it already does at result.hpp:48 (BASE_AUDIT rows 1 and 5)
 public:
  struct entry {
    property_def definition;
    property_value value;

    bool operator==(const entry& other) const = default;
  };

  // Adds a property. A second insert with an id the set already holds is
  // refused with kInvalidArgument: a duplicate id would make the value that
  // wins depend on insertion order.
  [[nodiscard]] result<void> insert(property_def definition,
                                    property_value value);

  // Replaces the value of an existing property. An id the set does not hold is
  // refused with kUnknownProperty rather than silently creating a property
  // with no definition.
  [[nodiscard]] result<void> assign(property_id id, property_value value);

  [[nodiscard]] const entry* find(property_id id) const;
  [[nodiscard]] const property_value* value_of(property_id id) const;

  [[nodiscard]] const std::map<property_id, entry>& entries() const noexcept;
  [[nodiscard]] std::size_t size() const noexcept;
  [[nodiscard]] bool empty() const noexcept;

  bool operator==(const property_set& other) const = default;

 private:
  std::map<property_id, entry> entries_;
};

}  // namespace qcore::project
