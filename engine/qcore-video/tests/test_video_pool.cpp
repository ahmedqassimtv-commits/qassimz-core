// qcore-video frame pool tests (video Stage C).
//
// The two promises the pool exists for are pinned here as pointer identity
// rather than as counters: a released buffer is handed back the same memory, and
// a buffer that still has a holder is never handed to a second one. The counters
// are asserted too, but they would pass on a pool that remapped every time.
#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/media/frame.hpp"
#include "qcore/result.hpp"
#include "qcore/video/errors.hpp"
#include "qcore/video/frame.hpp"
#include "qcore/video/pool.hpp"

namespace {

using qcore::media::pixel_format;
using qcore::video::frame;
using qcore::video::frame_pool;
using qcore::video::frame_shape;
using qcore::video::pool_options;

constexpr std::size_t kSmallFrameBytes = 16;  // 2x2 rgba8
constexpr std::size_t kLargeFrameBytes = 64;  // 4x4 rgba8

[[nodiscard]] frame_shape small_shape() { return frame_shape{.width = 2, .height = 2}; }
[[nodiscard]] frame_shape large_shape() { return frame_shape{.width = 4, .height = 4}; }

template <typename T>
[[nodiscard]] T required(const qcore::result<T>& maybe, const char* what) {
  if (!maybe.has_value()) {
    ADD_FAILURE() << "expected " << what << ", and the call refused: "
                  << maybe.error().message;
    return T{};
  }
  return maybe.value();
}

template <typename T>
[[nodiscard]] int refusal_code(const qcore::result<T>& refused) {
  if (refused.has_value()) {
    ADD_FAILURE() << "expected a refusal, and the call returned a value";
    return 0;
  }
  return refused.error().code;
}

[[nodiscard]] frame_pool make_pool(pool_options options) {
  auto made = frame_pool::create(options);
  EXPECT_TRUE(made.has_value());
  return std::move(made).take_value();
}

[[nodiscard]] pool_options options_for(std::size_t max_bytes, std::size_t max_buffers) {
  return pool_options{.max_bytes = max_bytes, .max_buffers = max_buffers};
}

}  // namespace

TEST(VideoPool, ReusesAReleasedBufferRatherThanRemapping) {
  // The whole point, asserted as identity: the second acquire of the same
  // layout returns the same address, because the first holder released it.
  auto pool = make_pool(options_for(kSmallFrameBytes * 4, 4));
  const void* first_address = nullptr;
  {
    const auto first = required(pool.acquire(pixel_format::rgba8, small_shape()),
                                "the first buffer");
    first_address = first->bytes().data();
    EXPECT_EQ(pool.live_count(), std::size_t{1});
    EXPECT_EQ(pool.created(), std::size_t{1});
  }
  EXPECT_EQ(pool.live_count(), std::size_t{0});
  EXPECT_EQ(pool.free_count(), std::size_t{1});
  EXPECT_EQ(pool.free_bytes(), kSmallFrameBytes);

  const auto second = required(pool.acquire(pixel_format::rgba8, small_shape()),
                               "the reused buffer");
  EXPECT_EQ(static_cast<const void*>(second->bytes().data()), first_address);
  EXPECT_EQ(pool.created(), std::size_t{1});
  EXPECT_EQ(pool.reuses(), std::size_t{1});
  EXPECT_EQ(pool.free_count(), std::size_t{0});
}

TEST(VideoPool, NeverHandsTheSameBufferToTwoHolders) {
  // Two live acquires of one layout are two buffers, whatever the budget says:
  // a pool that returned one address twice would hand two decoders the same
  // pixels.
  auto pool = make_pool(options_for(kSmallFrameBytes * 4, 4));
  const auto first = required(pool.acquire(pixel_format::rgba8, small_shape()), "one buffer");
  const auto second = required(pool.acquire(pixel_format::rgba8, small_shape()), "another");
  EXPECT_NE(first.get(), second.get());
  EXPECT_NE(first->bytes().data(), second->bytes().data());
  EXPECT_EQ(pool.live_count(), std::size_t{2});
  EXPECT_EQ(pool.reuses(), std::size_t{0});
  EXPECT_EQ(pool.created(), std::size_t{2});
}

TEST(VideoPool, KeepsALayoutPerShape) {
  // Rule 1: a small buffer is not handed out for a large frame.
  auto pool = make_pool(options_for(kLargeFrameBytes * 4, 4));
  auto small = required(pool.acquire(pixel_format::rgba8, small_shape()), "a small buffer");
  small.reset();
  const auto large = required(pool.acquire(pixel_format::rgba8, large_shape()), "a large buffer");
  EXPECT_EQ(large->size_bytes(), kLargeFrameBytes);
  EXPECT_EQ(pool.created(), std::size_t{2});
  EXPECT_EQ(pool.reuses(), std::size_t{0});
  // The small one is still free and still matches only the small layout.
  EXPECT_EQ(pool.free_count(), std::size_t{1});
  const auto small_again = required(pool.acquire(pixel_format::rgba8, small_shape()),
                                    "the small buffer back");
  EXPECT_EQ(small_again->size_bytes(), kSmallFrameBytes);
  EXPECT_EQ(pool.reuses(), std::size_t{1});
}

TEST(VideoPool, RefusesABufferItCannotHoldAndLeavesThePoolAlone) {
  // Rule 3: a buffer larger than the whole budget is refused, and nothing that
  // was already free is dropped to make room for something that cannot fit.
  auto pool = make_pool(options_for(kSmallFrameBytes * 2, 4));
  {
    const auto small = required(pool.acquire(pixel_format::rgba8, small_shape()), "a small buffer");
  }
  EXPECT_EQ(pool.free_count(), std::size_t{1});
  EXPECT_EQ(refusal_code(pool.acquire(pixel_format::rgba8, large_shape())),
            qcore::video::errors::kVideoPoolBudgetExhausted);
  EXPECT_EQ(pool.free_count(), std::size_t{1});
  EXPECT_EQ(pool.free_bytes(), kSmallFrameBytes);
}

TEST(VideoPool, DropsTheOldestFreeBufferToMakeRoomForANewOne) {
  // A pool of two small buffers asked for a third of the same layout while one
  // is live: the free one is dropped to make room, and the pool still holds no
  // more than its budget.
  auto pool = make_pool(options_for(kSmallFrameBytes * 2, 4));
  const auto held = required(pool.acquire(pixel_format::rgba8, small_shape()), "the live buffer");
  {
    const auto spare = required(pool.acquire(pixel_format::rgba8, small_shape()), "the spare");
  }
  EXPECT_EQ(pool.free_count(), std::size_t{1});
  // Two live now: the budget holds two buffers, so the free one is dropped.
  const auto second = required(pool.acquire(pixel_format::rgba8, small_shape()), "the second live");
  EXPECT_NE(held.get(), second.get());
  EXPECT_EQ(pool.free_count(), std::size_t{0});
  EXPECT_EQ(pool.live_count(), std::size_t{2});
  EXPECT_EQ(pool.free_bytes(), std::size_t{0});
}

TEST(VideoPool, ClearDropsFreeBuffersAndLiveOnesStillReturn) {
  auto pool = make_pool(options_for(kSmallFrameBytes * 4, 4));
  auto held = required(pool.acquire(pixel_format::rgba8, small_shape()), "a buffer");
  held.reset();
  ASSERT_EQ(pool.free_count(), std::size_t{1});
  pool.clear();
  EXPECT_EQ(pool.free_count(), std::size_t{0});
  EXPECT_EQ(pool.free_bytes(), std::size_t{0});
  const auto again = required(pool.acquire(pixel_format::rgba8, small_shape()), "a new buffer");
  EXPECT_EQ(pool.created(), std::size_t{2});
  EXPECT_EQ(again->size_bytes(), kSmallFrameBytes);
}

TEST(VideoPool, RefusesPastItsBufferCountAndReusesWhenOneIsReleased) {
  // The count half of the rule: the pool holds one buffer, so a second live one
  // is refused with the same code, and once the first is released the next
  // acquire is a reuse rather than a third buffer.
  auto pool = make_pool(options_for(kSmallFrameBytes * 4, 1));
  auto first = required(pool.acquire(pixel_format::rgba8, small_shape()), "the only buffer");
  const void* address = first->bytes().data();
  EXPECT_EQ(refusal_code(pool.acquire(pixel_format::rgba8, small_shape())),
            qcore::video::errors::kVideoPoolBudgetExhausted);
  first.reset();
  EXPECT_EQ(pool.free_count(), std::size_t{1});
  const auto again = required(pool.acquire(pixel_format::rgba8, small_shape()),
                              "the released buffer");
  EXPECT_EQ(static_cast<const void*>(again->bytes().data()), address);
  EXPECT_EQ(pool.created(), std::size_t{1});
  EXPECT_EQ(pool.reuses(), std::size_t{1});
}

TEST(VideoPool, RefusesAPoolThatCanHoldNothing) {
  EXPECT_EQ(refusal_code(frame_pool::create(options_for(0, 4))),
            qcore::video::errors::kVideoInvalidSchedulerOptions);
  EXPECT_EQ(refusal_code(frame_pool::create(options_for(kSmallFrameBytes, 0))),
            qcore::video::errors::kVideoInvalidSchedulerOptions);
}

TEST(VideoPool, RefusesALayoutTheFrameRefuses) {
  auto pool = make_pool(options_for(kLargeFrameBytes * 4, 4));
  EXPECT_EQ(refusal_code(pool.acquire(pixel_format::rgba8, frame_shape{.width = 0, .height = 2})),
            qcore::video::errors::kVideoFrameShapeRefused);
  EXPECT_EQ(refusal_code(pool.acquire(pixel_format::rgba8, small_shape(), 4U)),
            qcore::video::errors::kVideoFrameShapeRefused);
}

TEST(VideoPool, HandsOutABufferWithThePreviousBytesStillInIt) {
  // The claim this stage rests on is an absence: the pooled path does no zero
  // fill and no copy on hand-out, so a decoder that writes every byte it reads
  // pays for the write and nothing else. A timing comparison can pass for the
  // wrong reason, so the absence is pinned here directly. A buffer that held
  // known bytes comes back at the same address with those bytes still in it,
  // and the bytes the second holder did not write are still the first holder's.
  auto pool = make_pool(options_for(kLargeFrameBytes * 4, 4));
  constexpr auto kFirst = std::byte{0x5A};
  constexpr auto kSecond = std::byte{0xA5};
  const void* address = nullptr;
  {
    const auto first = required(pool.acquire(pixel_format::rgba8, large_shape()),
                                "the first buffer");
    address = first->bytes().data();
    auto writable = first->mutable_bytes();
    std::fill(writable.begin(), writable.end(), kFirst);
  }

  const auto second = required(pool.acquire(pixel_format::rgba8, large_shape()),
                               "the reused buffer");
  EXPECT_EQ(static_cast<const void*>(second->bytes().data()), address);
  EXPECT_EQ(pool.reuses(), std::size_t{1});
  EXPECT_EQ(pool.created(), std::size_t{1});

  // Nothing was zeroed or copied on the way out.
  const auto kept = second->bytes();
  EXPECT_EQ(kept.size(), kLargeFrameBytes);
  for (std::size_t i = 0; i < kept.size(); ++i) {
    EXPECT_EQ(static_cast<unsigned>(kept[i]), static_cast<unsigned>(kFirst))
        << "byte " << i << " was overwritten on hand-out";
  }

  // A decoder writes its frame. The bytes it wrote are its own and the bytes it
  // did not write are still the previous holder's, which is what "no fill"
  // means in the only place it is observable.
  const std::size_t written = kept.size() / 2;
  auto writable = second->mutable_bytes();
  std::fill(writable.begin(), writable.begin() + static_cast<std::ptrdiff_t>(written), kSecond);
  const auto after = second->bytes();
  for (std::size_t i = 0; i < written; ++i) {
    EXPECT_EQ(static_cast<unsigned>(after[i]), static_cast<unsigned>(kSecond)) << "byte " << i;
  }
  for (std::size_t i = written; i < after.size(); ++i) {
    EXPECT_EQ(static_cast<unsigned>(after[i]), static_cast<unsigned>(kFirst))
        << "byte " << i << " past the write was not the previous holder's";
  }

  // The contrast that makes this a test about the pool rather than about
  // frames: the zeroing creation path would have handed out zeros here.
  const auto zeroed = frame::create(pixel_format::rgba8, large_shape());
  if (!zeroed.has_value()) {
    ADD_FAILURE() << "expected a created frame, and the call refused: " << zeroed.error().message;
    return;
  }
  EXPECT_EQ(static_cast<unsigned>(zeroed.value().bytes()[0]), 0U);
}
