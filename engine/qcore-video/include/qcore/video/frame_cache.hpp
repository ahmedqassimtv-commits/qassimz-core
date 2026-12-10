// qcore::video::frame_cache — a small cache of finished frames with one
// documented eviction rule (video Stage A).
//
// The rule, in full, because a cache whose rule is "least recently used" and
// nothing else is a cache whose behaviour depends on which tests ran first:
//
//   1. A key is the sequence, the frame number, and the exact shape asked for
//      (format, width, height). The same frame at two sizes is two entries,
//      because those are two different sets of bytes.
//   2. find() on a present key marks that entry most recently used and returns
//      it. contains() answers the same question without touching recency. What
//      find() returns is std::shared_ptr<const frame>: a cache hit has more
//      than one holder by construction, so the compiler, not a comment, is what
//      stops a holder writing pixels another holder is reading.
//   3. insert() of a key that is already present replaces the stored frame,
//      corrects the byte total, and marks it most recently used. A replacement
//      is not an eviction and does not raise evictions().
//   4. insert() of a new key evicts least-recently-used entries until the new
//      frame fits, then stores it. Every removed entry raises evictions() by
//      one. The cache never holds more than max_bytes().
//   5. A frame larger than max_bytes() is refused with
//      kVideoFrameTooLargeForCache and nothing is evicted: an impossible insert
//      must not empty a cache that was in use.
//   6. Recency is a strictly increasing counter, so the order is total and no
//      two entries ever share a place in it. That is what makes the eviction
//      order a fact a test can assert instead of a fact a test can hope for.
//
// The container is a vector with a linear scan. A cache here holds tens of
// frames, not thousands: the frame that matters is the one being played, and a
// hash map would be a change to make when a profile asks for it, not before.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "qcore/result.hpp"
#include "qcore/video/frame.hpp"
#include "qcore/video/request.hpp"

namespace qcore::video {

struct frame_key {
  std::uint64_t sequence_id = 0;
  std::int64_t frame_number = 0;
  media::pixel_format format = media::pixel_format::rgba8;
  frame_shape shape{};

  bool operator==(const frame_key& other) const = default;
};

// The key a request asks for.
[[nodiscard]] frame_key key_for(const frame_request& request);

class frame_cache {
 public:
  // The whole budget in bytes. Zero holds nothing, which is a usable cache: a
  // caller that has not decided a budget gets no caching rather than an
  // arbitrary one.
  explicit frame_cache(std::size_t max_bytes);

  frame_cache(const frame_cache&) = delete;
  frame_cache& operator=(const frame_cache&) = delete;
  frame_cache(frame_cache&&) noexcept = default;
  frame_cache& operator=(frame_cache&&) noexcept = default;
  ~frame_cache() = default;

  [[nodiscard]] bool contains(const frame_key& key) const noexcept;

  // A hit marks the entry most recently used. A miss returns nullptr. The
  // frame comes back const: see rule 2 in the file header.
  [[nodiscard]] std::shared_ptr<const frame> find(const frame_key& key);

  // Stores a frame under its key, applying the rule above. Refuses a null
  // frame (kInvalidArgument), a frame whose format or shape is not the key's
  // (kVideoFrameShapeRefused: the key would otherwise name pixels it does not
  // hold), and a frame larger than the whole budget
  // (kVideoFrameTooLargeForCache).
  [[nodiscard]] result<void> insert(const frame_key& key,
                                    std::shared_ptr<const frame> image);

  void clear() noexcept;

  [[nodiscard]] std::size_t size_bytes() const noexcept { return size_bytes_; }
  [[nodiscard]] std::size_t count() const noexcept { return entries_.size(); }
  [[nodiscard]] std::size_t evictions() const noexcept { return evictions_; }
  [[nodiscard]] std::size_t max_bytes() const noexcept { return max_bytes_; }

 private:
  struct entry {
    std::shared_ptr<const frame> image;
    std::uint64_t used_at = 0;
  };

  // The index of the entry for `key`, or entries_.size() when the key is
  // absent. A linear scan over a handful of entries; see the file header.
  [[nodiscard]] std::size_t index_of(const frame_key& key) const noexcept;

  std::vector<std::pair<frame_key, entry>> entries_;
  std::size_t max_bytes_ = 0;
  std::size_t size_bytes_ = 0;
  std::size_t evictions_ = 0;
  std::uint64_t use_counter_ = 0;
};

}  // namespace qcore::video
