// qcore::text::style — the face request a run is shaped with (ORDER 68
// Stage A). A plain value: it names a family, it does not open one. The
// default family is IBM Plex Sans Arabic, the owner's D5 decision, which is
// also the corpus face the later stages measure against.
#pragma once

#include <cstdint>
#include <string>

#include "qcore/result.hpp"

namespace qcore::text {

// The direction a run is laid out in. `automatic` defers to the bidi stage;
// Stage A records it and shapes nothing, so the value is a promise about
// later behaviour, not a claim about this one.
enum class direction : std::uint8_t { left_to_right, right_to_left, automatic };

// Sizes and advances in this module are 26.6 fixed point (64 units per
// point), the unit FreeType and HarfBuzz both speak, so Stage B converts
// nothing at the boundary.
inline constexpr std::int32_t kFixedPointScale = 64;

// The largest size a style may name: 1024 points. Past that a caller is
// describing a poster in a text API, and the fixed-point metrics a line
// carries would stop being meaningful long before the cap.
inline constexpr std::int32_t kMaxSize26_6 = 1024 * kFixedPointScale;

inline constexpr std::uint16_t kMinWeight = 100;
inline constexpr std::uint16_t kMaxWeight = 900;

// One face request. Copyable, comparable by value, owning nothing but its
// two name strings.
struct style {
  std::string font_family = "IBM Plex Sans Arabic";
  std::int32_t size_26_6 = 16 * kFixedPointScale;
  std::uint16_t weight = 400;
  bool italic = false;
  direction run_direction = direction::automatic;
  // BCP 47 tag, kept as written. Stage A checks only that it is not empty;
  // resolving it against a face is the shaping stage's work.
  std::string language = "ar";

  bool operator==(const style& other) const = default;
};

// The one place a style is judged. Every entry point that takes a style
// calls this first, so a bad style fails the same way everywhere: a size
// outside 1..kMaxSize26_6, a weight outside kMinWeight..kMaxWeight, or an
// empty family or language name is kTextInvalidStyle.
result<void> validate_style(const style& value);

}  // namespace qcore::text
