// qcore::project::keyframe — a time-varying property's keyframes (ORDER 65
// item 2, Stage C).
//
// A position is an integer tick from the one time base in qcore-media: no
// float seconds anywhere, and no second definition of the tick.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "qcore/media/time.hpp"
#include "qcore/project/errors.hpp"
#include "qcore/project/property.hpp"
#include "qcore/result.hpp"

namespace qcore::project {

// How a value travels from this keyframe to the next. The set of
// interpolation codes a project file uses is not documented where this
// repository can cite it; these three are the model's own vocabulary, and a
// reader that meets a code it does not know records it as `hold` and reports
// the tag rather than guessing at a curve.
enum class interpolation : std::uint8_t {
  hold = 0,
  linear = 1,
  smooth = 2,
};

struct keyframe {
  std::int64_t ticks = 0;
  property_value value;
  interpolation mode = interpolation::linear;

  bool operator==(const keyframe& other) const = default;
};

// A track of keyframes, always iterated in ascending tick order whatever
// order the keyframes arrive in.
class keyframe_track {
 public:
  // A frame position at a rate, converted through qcore-media's one
  // conversion pair. Refuses an invalid rate and an int64 overflow.
  [[nodiscard]] static result<std::int64_t> position_of_frames(
      std::int64_t frames, media::rational_rate rate);

  // Inserts a keyframe at its own position, so an out-of-order insert lands in
  // order. A second keyframe at a position the track already holds is refused
  // with kInvalidArgument: one value per position is what makes evaluation
  // well defined.
  [[nodiscard]] result<void> insert(keyframe key);

  // Removes the keyframe at a position. Returns whether there was one.
  bool remove(std::int64_t ticks);

  [[nodiscard]] const keyframe* at(std::int64_t ticks) const;
  [[nodiscard]] const std::vector<keyframe>& keys() const noexcept;
  [[nodiscard]] std::size_t size() const noexcept;
  [[nodiscard]] bool empty() const noexcept;

  bool operator==(const keyframe_track& other) const = default;

 private:
  std::vector<keyframe> keys_;
};

}  // namespace qcore::project
