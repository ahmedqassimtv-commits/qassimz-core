// qcore::project::class_id — a 16-byte class identifier (ORDER 65 item 2).
//
// A project file states a stable GUID per class (the `ClassID` attribute), and
// the same shape identifies an object (the `ObjectUID` reference style). The
// bytes are stored in the order the hex digits appear in the text: nothing
// here reinterprets them as a Windows GUID with reordered fields, so a value
// read from a file and written back is the same 16 bytes. Which GUIDs exist is
// data, not a constant in this header.
#pragma once

#include <array>
#include <compare>
#include <cstdint>
#include <string>
#include <string_view>

#include "qcore/project/errors.hpp"
#include "qcore/result.hpp"

namespace qcore::project {

struct class_id {
  std::array<std::uint8_t, 16> bytes{};

  auto operator<=>(const class_id& other) const = default;

  // True when every byte is zero, which is how a file says "no GUID here".
  [[nodiscard]] bool is_zero() const noexcept;

  // "6a15d903-8739-11d5-af2d-9b7855ad8974": 8-4-4-4-12 lowercase hex, the shape
  // a project file states, in the same byte order.
  [[nodiscard]] std::string to_string() const;

  // Reads that shape back, and also the undashed 32-digit form. Refuses a
  // wrong length, a non-hex digit, or dashes anywhere but the three positions
  // above.
  [[nodiscard]] static result<class_id> parse(std::string_view text);
};

}  // namespace qcore::project
