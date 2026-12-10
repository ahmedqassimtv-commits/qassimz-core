// qcore::video frame cache: the eviction rule in frame_cache.hpp, applied
// (video Stage A).
#include "qcore/video/frame_cache.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#include "detail/error_util.hpp"

namespace qcore::video {
namespace {

[[nodiscard]] result<void> cache_refused(int code, std::string message) {
  return result<void>::err(detail::video_error(code, std::move(message)));
}

[[nodiscard]] std::string describe_shape(const frame_key& key) {
  return std::to_string(key.shape.width) + "x" + std::to_string(key.shape.height);
}

}  // namespace

frame_key key_for(const frame_request& request) {
  frame_key key{};
  key.sequence_id = request.sequence_id;
  key.frame_number = request.frame_number;
  key.format = request.format;
  key.shape = request.shape;
  return key;
}

frame_cache::frame_cache(std::size_t max_bytes) : max_bytes_(max_bytes) {}

std::size_t frame_cache::index_of(const frame_key& key) const noexcept {
  const auto found = std::find_if(
      entries_.begin(), entries_.end(),
      [&key](const std::pair<frame_key, entry>& held) { return held.first == key; });
  return static_cast<std::size_t>(found - entries_.begin());
}

bool frame_cache::contains(const frame_key& key) const noexcept {
  return index_of(key) != entries_.size();
}

std::shared_ptr<const frame> frame_cache::find(const frame_key& key) {
  const std::size_t index = index_of(key);
  if (index == entries_.size()) {
    return nullptr;
  }
  // A hit is a use: the entry becomes the most recently used one, which is
  // what keeps a frame that is being played from being the next one evicted.
  ++use_counter_;
  entries_[index].second.used_at = use_counter_;
  return entries_[index].second.image;
}

result<void> frame_cache::insert(const frame_key& key,
                                 std::shared_ptr<const frame> image) {
  if (image == nullptr) {
    return cache_refused(qcore::errors::kInvalidArgument,
                         "a cache entry needs a frame");
  }
  if (image->format() != key.format || !(image->shape() == key.shape)) {
    return cache_refused(errors::kVideoFrameShapeRefused,
                         "the frame is " + std::to_string(image->width()) + "x" +
                             std::to_string(image->height()) +
                             " and the key names " + describe_shape(key));
  }
  const std::size_t needed = image->size_bytes();
  if (needed > max_bytes_) {
    return cache_refused(errors::kVideoFrameTooLargeForCache,
                         "a frame of " + std::to_string(needed) +
                             " bytes does not fit a cache of " +
                             std::to_string(max_bytes_) + " bytes");
  }
  const std::size_t existing = index_of(key);
  if (existing != entries_.size()) {
    // Rule 3 with rule 4 applied: a replacement is not itself an eviction, but
    // the size it admits is the new frame's, so the eviction loop runs exactly
    // as it does for a new key. The key carries the shape and not the stride,
    // and a producer may pad rows, so one key can name two byte counts; without
    // this the cache could hold more than max_bytes() and rule 4 would be a
    // claim rather than an invariant.
    const std::size_t previous = entries_[existing].second.image->size_bytes();
    size_bytes_ -= previous;
    entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(existing));
    while (size_bytes_ + needed > max_bytes_) {
      const auto oldest = std::min_element(
          entries_.begin(), entries_.end(),
          [](const std::pair<frame_key, entry>& left,
             const std::pair<frame_key, entry>& right) {
            return left.second.used_at < right.second.used_at;
          });
      size_bytes_ -= oldest->second.image->size_bytes();
      entries_.erase(oldest);
      ++evictions_;
    }
    ++use_counter_;
    entries_.emplace_back(key, entry{std::move(image), use_counter_});
    size_bytes_ += needed;
    return result<void>::ok();
  }
  // Rule 4: least recently used first. The recency counter is strictly
  // increasing, so the minimum is unique and the order is total.
  while (size_bytes_ + needed > max_bytes_) {
    const auto oldest = std::min_element(
        entries_.begin(), entries_.end(),
        [](const std::pair<frame_key, entry>& left,
           const std::pair<frame_key, entry>& right) {
          return left.second.used_at < right.second.used_at;
        });
    size_bytes_ -= oldest->second.image->size_bytes();
    entries_.erase(oldest);
    ++evictions_;
  }
  ++use_counter_;
  entries_.emplace_back(key, entry{std::move(image), use_counter_});
  size_bytes_ += needed;
  return result<void>::ok();
}

void frame_cache::clear() noexcept {
  // A clear is not an eviction: the counter of rule 4 keeps its value, and
  // evictions() keeps counting only what the rule removed.
  entries_.clear();
  size_bytes_ = 0;
}

}  // namespace qcore::video
