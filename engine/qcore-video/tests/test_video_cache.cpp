// qcore-video frame cache tests (video Stage A).
//
// The budget in each test is written as the arithmetic it is: a 2x2 rgba8
// frame is 16 bytes, a 4x4 rgba8 frame is 64 bytes, so a 32-byte budget holds
// exactly two of the small ones.
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <memory>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/media/frame.hpp"
#include "qcore/result.hpp"
#include "qcore/video/errors.hpp"
#include "qcore/video/frame.hpp"
#include "qcore/video/frame_cache.hpp"

namespace {

using qcore::media::pixel_format;
using qcore::video::frame;
using qcore::video::frame_cache;
using qcore::video::frame_key;
using qcore::video::frame_shape;

constexpr std::size_t kSmallFrameBytes = 16;  // 2x2 rgba8
constexpr std::size_t kLargeFrameBytes = 64;  // 4x4 rgba8

[[nodiscard]] frame_shape small_shape() { return frame_shape{.width = 2, .height = 2}; }
[[nodiscard]] frame_shape large_shape() { return frame_shape{.width = 4, .height = 4}; }

[[nodiscard]] std::shared_ptr<frame> make_frame(frame_shape shape) {
  auto created = frame::create(pixel_format::rgba8, shape);
  EXPECT_TRUE(created.has_value());
  if (!created.has_value()) {
    return nullptr;
  }
  return std::make_shared<frame>(std::move(created).take_value());
}

[[nodiscard]] frame_key key_of(std::int64_t frame_number, frame_shape shape) {
  return frame_key{.sequence_id = 1,
                   .frame_number = frame_number,
                   .format = pixel_format::rgba8,
                   .shape = shape};
}

// The code of a refusal. A call that returned a value instead is reported as a
// failure rather than read through error(), which would abort the whole binary
// and hide the tests after it.
template <typename T>
[[nodiscard]] int refusal_code(const qcore::result<T>& refused) {
  if (refused.has_value()) {
    ADD_FAILURE() << "expected a refusal, and the call returned a value";
    return 0;
  }
  return refused.error().code;
}

}  // namespace

TEST(VideoCache, MissesOnAnEmptyCache) {
  frame_cache cache{2 * kSmallFrameBytes};
  EXPECT_FALSE(cache.contains(key_of(1, small_shape())));
  EXPECT_EQ(cache.find(key_of(1, small_shape())), nullptr);
  EXPECT_EQ(cache.count(), std::size_t{0});
  EXPECT_EQ(cache.size_bytes(), std::size_t{0});
}

TEST(VideoCache, ReturnsTheStoredFrameOnAHit) {
  frame_cache cache{2 * kSmallFrameBytes};
  auto image = make_frame(small_shape());
  ASSERT_TRUE(cache.insert(key_of(1, small_shape()), image).has_value());
  EXPECT_TRUE(cache.contains(key_of(1, small_shape())));
  EXPECT_EQ(cache.find(key_of(1, small_shape())), image);
  EXPECT_EQ(cache.count(), std::size_t{1});
  EXPECT_EQ(cache.size_bytes(), kSmallFrameBytes);
}

TEST(VideoCache, AFindHandsOutAConstFrame) {
  // Rule 2 says a hit is shared, so it comes back const. The static assertion
  // is the test that cannot rot: if find() ever hands out a writable frame
  // again, this file stops compiling rather than the convention quietly going
  // back to being a comment.
  frame_cache cache(kSmallFrameBytes * 2);
  const auto image = make_frame(small_shape());
  ASSERT_TRUE(cache.insert(key_of(1, small_shape()), image).has_value());
  static_assert(std::is_same_v<decltype(cache.find(key_of(1, small_shape()))),
                               std::shared_ptr<const frame>>,
                "a cache hit is const");
  const auto hit = cache.find(key_of(1, small_shape()));
  ASSERT_NE(hit, nullptr);
  EXPECT_EQ(hit.get(), image.get());
  EXPECT_EQ(hit->size_bytes(), kSmallFrameBytes);
}

TEST(VideoCache, ContainsDoesNotChangeRecency) {
  // Rule 2: only find() is a use. Two frames fill the budget, contains() on the
  // older one leaves it the older one, so the third insert evicts it.
  frame_cache cache{2 * kSmallFrameBytes};
  ASSERT_TRUE(cache.insert(key_of(1, small_shape()), make_frame(small_shape())).has_value());
  ASSERT_TRUE(cache.insert(key_of(2, small_shape()), make_frame(small_shape())).has_value());
  EXPECT_TRUE(cache.contains(key_of(1, small_shape())));
  ASSERT_TRUE(cache.insert(key_of(3, small_shape()), make_frame(small_shape())).has_value());
  EXPECT_FALSE(cache.contains(key_of(1, small_shape())));
  EXPECT_TRUE(cache.contains(key_of(2, small_shape())));
  EXPECT_TRUE(cache.contains(key_of(3, small_shape())));
  EXPECT_EQ(cache.evictions(), std::size_t{1});
}

TEST(VideoCache, EvictsTheLeastRecentlyUsedFrame) {
  // Rule 4: find() on frame 1 makes frame 2 the least recently used, so frame 2
  // is the one the third insert removes.
  frame_cache cache{2 * kSmallFrameBytes};
  ASSERT_TRUE(cache.insert(key_of(1, small_shape()), make_frame(small_shape())).has_value());
  ASSERT_TRUE(cache.insert(key_of(2, small_shape()), make_frame(small_shape())).has_value());
  ASSERT_NE(cache.find(key_of(1, small_shape())), nullptr);
  ASSERT_TRUE(cache.insert(key_of(3, small_shape()), make_frame(small_shape())).has_value());
  EXPECT_TRUE(cache.contains(key_of(1, small_shape())));
  EXPECT_FALSE(cache.contains(key_of(2, small_shape())));
  EXPECT_TRUE(cache.contains(key_of(3, small_shape())));
}

TEST(VideoCache, ReplacingAPresentKeyIsNotAnEviction) {
  // Rule 3: the key is already there, so nothing is removed and the byte total
  // does not double count.
  frame_cache cache{2 * kSmallFrameBytes};
  ASSERT_TRUE(cache.insert(key_of(1, small_shape()), make_frame(small_shape())).has_value());
  ASSERT_TRUE(cache.insert(key_of(2, small_shape()), make_frame(small_shape())).has_value());
  auto replacement = make_frame(small_shape());
  ASSERT_TRUE(cache.insert(key_of(1, small_shape()), replacement).has_value());
  EXPECT_EQ(cache.count(), std::size_t{2});
  EXPECT_EQ(cache.size_bytes(), 2 * kSmallFrameBytes);
  EXPECT_EQ(cache.evictions(), std::size_t{0});
  EXPECT_EQ(cache.find(key_of(1, small_shape())), replacement);
}

TEST(VideoCache, RefusesAFrameLargerThanTheWholeBudgetAndEvictsNothing) {
  // Rule 5: a 64-byte frame cannot fit a 16-byte cache, and asking for it must
  // not take the 16-byte frame that was in there with it.
  frame_cache cache{kSmallFrameBytes};
  ASSERT_TRUE(cache.insert(key_of(1, small_shape()), make_frame(small_shape())).has_value());
  EXPECT_EQ(refusal_code(cache.insert(key_of(2, large_shape()), make_frame(large_shape()))),
            qcore::video::errors::kVideoFrameTooLargeForCache);
  EXPECT_EQ(cache.count(), std::size_t{1});
  EXPECT_EQ(cache.size_bytes(), kSmallFrameBytes);
  EXPECT_EQ(cache.evictions(), std::size_t{0});
  EXPECT_TRUE(cache.contains(key_of(1, small_shape())));
}

TEST(VideoCache, KeepsTheByteTotalAcrossEvictions) {
  // A 48-byte budget holds three 16-byte frames; a fourth evicts one, so the
  // total stays at 48 and the count stays at three.
  frame_cache cache{3 * kSmallFrameBytes};
  ASSERT_TRUE(cache.insert(key_of(1, small_shape()), make_frame(small_shape())).has_value());
  ASSERT_TRUE(cache.insert(key_of(2, small_shape()), make_frame(small_shape())).has_value());
  ASSERT_TRUE(cache.insert(key_of(3, small_shape()), make_frame(small_shape())).has_value());
  EXPECT_EQ(cache.size_bytes(), 3 * kSmallFrameBytes);
  ASSERT_TRUE(cache.insert(key_of(4, small_shape()), make_frame(small_shape())).has_value());
  EXPECT_EQ(cache.count(), std::size_t{3});
  EXPECT_EQ(cache.size_bytes(), 3 * kSmallFrameBytes);
  EXPECT_EQ(cache.evictions(), std::size_t{1});
  EXPECT_FALSE(cache.contains(key_of(1, small_shape())));
  EXPECT_TRUE(cache.contains(key_of(4, small_shape())));
}

TEST(VideoCache, CountsOneEvictionPerRemovedEntry) {
  // Two inserts past the budget remove two entries, in the order the rule
  // gives: frame 1 first, then frame 2.
  frame_cache cache{2 * kSmallFrameBytes};
  ASSERT_TRUE(cache.insert(key_of(1, small_shape()), make_frame(small_shape())).has_value());
  ASSERT_TRUE(cache.insert(key_of(2, small_shape()), make_frame(small_shape())).has_value());
  ASSERT_TRUE(cache.insert(key_of(3, small_shape()), make_frame(small_shape())).has_value());
  EXPECT_EQ(cache.evictions(), std::size_t{1});
  ASSERT_TRUE(cache.insert(key_of(4, small_shape()), make_frame(small_shape())).has_value());
  EXPECT_EQ(cache.evictions(), std::size_t{2});
  EXPECT_FALSE(cache.contains(key_of(1, small_shape())));
  EXPECT_FALSE(cache.contains(key_of(2, small_shape())));
  EXPECT_TRUE(cache.contains(key_of(3, small_shape())));
  EXPECT_TRUE(cache.contains(key_of(4, small_shape())));
}

TEST(VideoCache, RefusesAKeyThatDoesNotMatchTheFrame) {
  // A key is the shape as well as the frame number: storing a 4x4 frame under a
  // 2x2 key would make the cache answer a request with pixels it did not ask
  // for.
  frame_cache cache{2 * kLargeFrameBytes};
  EXPECT_EQ(refusal_code(cache.insert(key_of(1, small_shape()), make_frame(large_shape()))),
            qcore::video::errors::kVideoFrameShapeRefused);
  EXPECT_EQ(cache.count(), std::size_t{0});
}

TEST(VideoCache, RefusesANullFrame) {
  frame_cache cache{2 * kSmallFrameBytes};
  EXPECT_EQ(refusal_code(cache.insert(key_of(1, small_shape()), nullptr)),
            qcore::errors::kInvalidArgument);
  EXPECT_EQ(cache.count(), std::size_t{0});
}

TEST(VideoCache, ClearEmptiesTheCache) {
  frame_cache cache{2 * kSmallFrameBytes};
  ASSERT_TRUE(cache.insert(key_of(1, small_shape()), make_frame(small_shape())).has_value());
  ASSERT_TRUE(cache.insert(key_of(2, small_shape()), make_frame(small_shape())).has_value());
  cache.clear();
  EXPECT_EQ(cache.count(), std::size_t{0});
  EXPECT_EQ(cache.size_bytes(), std::size_t{0});
  EXPECT_FALSE(cache.contains(key_of(1, small_shape())));
  // A clear is not the eviction rule removing anything, so the counter keeps
  // its value and a later insert can still be counted.
  EXPECT_EQ(cache.evictions(), std::size_t{0});
}

TEST(VideoCache, AZeroBudgetHoldsNothing) {
  frame_cache cache{0};
  EXPECT_EQ(refusal_code(cache.insert(key_of(1, small_shape()), make_frame(small_shape()))),
            qcore::video::errors::kVideoFrameTooLargeForCache);
  EXPECT_EQ(cache.count(), std::size_t{0});
  EXPECT_EQ(cache.max_bytes(), std::size_t{0});
}

TEST(VideoCache, TheKeyIncludesTheShape) {
  // The same frame number at two sizes is two entries, because they are two
  // different sets of bytes.
  frame_cache cache{kSmallFrameBytes + kLargeFrameBytes};
  ASSERT_TRUE(cache.insert(key_of(1, small_shape()), make_frame(small_shape())).has_value());
  ASSERT_TRUE(cache.insert(key_of(1, large_shape()), make_frame(large_shape())).has_value());
  EXPECT_EQ(cache.count(), std::size_t{2});
  EXPECT_EQ(cache.size_bytes(), kSmallFrameBytes + kLargeFrameBytes);
  EXPECT_NE(cache.find(key_of(1, small_shape())), nullptr);
  EXPECT_NE(cache.find(key_of(1, large_shape())), nullptr);
}

TEST(VideoCache, EvictsOnReplacementWhenTheNewFrameDoesNotFit) {
  // Rule 4 is an invariant, not a claim. A packed 1280x720 rgba8 frame is 5120
  // bytes a row and 3686400 bytes; a packed 1000x500 frame is 2000000 bytes, so
  // the two fill 5686400 of a 6291456-byte (6 MiB) budget. The same key
  // replaced by the same shape at a padded stride of 7168 is 5160960 bytes, and
  // 2000000 + 5160960 is 7160960, which is over the budget: the replacement has
  // to evict the other frame rather than walk past the limit.
  frame_cache cache{6291456};
  const frame_shape wide{.width = 1280, .height = 720};
  const frame_shape narrow{.width = 1000, .height = 500};
  auto packed = frame::create(pixel_format::rgba8, wide);
  ASSERT_TRUE(packed.has_value());
  ASSERT_TRUE(cache
                  .insert(key_of(1, wide),
                          std::make_shared<frame>(std::move(packed).take_value()))
                  .has_value());
  ASSERT_TRUE(cache.insert(key_of(2, narrow), make_frame(narrow)).has_value());
  EXPECT_EQ(cache.size_bytes(), std::size_t{5686400});
  auto padded = frame::create(pixel_format::rgba8, wide, 7168U);
  ASSERT_TRUE(padded.has_value());
  ASSERT_TRUE(cache
                  .insert(key_of(1, wide),
                          std::make_shared<frame>(std::move(padded).take_value()))
                  .has_value());
  EXPECT_EQ(cache.size_bytes(), std::size_t{5160960});
  EXPECT_EQ(cache.count(), std::size_t{1});
  EXPECT_EQ(cache.evictions(), std::size_t{1});
  EXPECT_FALSE(cache.contains(key_of(2, narrow)));
  const auto stored = cache.find(key_of(1, wide));
  ASSERT_NE(stored, nullptr);
  EXPECT_EQ(stored->stride(), 7168U);
}
