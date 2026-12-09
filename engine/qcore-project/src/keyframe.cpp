// qcore::project::keyframe_track implementation (ORDER 65 item 2, Stage C).
#include "qcore/project/keyframe.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>

#include "detail/error_util.hpp"

namespace qcore::project {

result<std::int64_t> keyframe_track::position_of_frames(
    std::int64_t frames, media::rational_rate rate) {
  return media::frames_to_ticks(frames, rate);
}

result<void> keyframe_track::insert(keyframe key) {
  // The position is the keyframe's own tick, so an out-of-order insert lands
  // where it belongs and the vector stays ascending.
  const auto position =
      std::lower_bound(keys_.begin(), keys_.end(), key.ticks,
                       [](const keyframe& existing, std::int64_t ticks) {
                         return existing.ticks < ticks;
                       });
  if (position != keys_.end() && position->ticks == key.ticks) {
    return result<void>::err(detail::project_error(
        errors::kInvalidArgument,
        "duplicate keyframe position: " + std::to_string(key.ticks) +
            " ticks already has a keyframe"));
  }
  keys_.insert(position, std::move(key));
  return result<void>::ok();
}

bool keyframe_track::remove(std::int64_t ticks) {
  const auto position = std::find_if(
      keys_.begin(), keys_.end(),
      [ticks](const keyframe& existing) { return existing.ticks == ticks; });
  if (position == keys_.end()) {
    return false;
  }
  keys_.erase(position);
  return true;
}

const keyframe* keyframe_track::at(std::int64_t ticks) const {
  const auto position = std::find_if(
      keys_.begin(), keys_.end(),
      [ticks](const keyframe& existing) { return existing.ticks == ticks; });
  return position == keys_.end() ? nullptr : &(*position);
}

const std::vector<keyframe>& keyframe_track::keys() const noexcept {
  return keys_;
}

std::size_t keyframe_track::size() const noexcept {
  return keys_.size();
}

bool keyframe_track::empty() const noexcept {
  return keys_.empty();
}

}  // namespace qcore::project
