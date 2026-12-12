// qcore-video frame pool: the threading contract (E0.6).
//
// These are the regression guards for the pool's invariants under concurrent
// use, not a proof that the race is gone. The proof is the ThreadSanitizer leg:
// the pool's release path runs on whichever thread drops the last holder, so a
// stress loop that merely checks counters can pass on corrupted state, and one
// did before this was fixed. What is asserted here is what a corrupted state
// breaks: exact counts, a budget that is never exceeded, and a buffer that
// comes home from a thread that never acquired it.
#include <gtest/gtest.h>

#include <atomic>
#include <cstddef>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#include "qcore/media/frame.hpp"
#include "qcore/result.hpp"
#include "qcore/video/frame.hpp"
#include "qcore/video/pool.hpp"

namespace {

using qcore::media::pixel_format;
using qcore::video::frame_pool;
using qcore::video::frame_shape;
using qcore::video::pool_options;

constexpr std::size_t kSmallFrameBytes = 16;  // 2x2 rgba8

[[nodiscard]] frame_shape small_shape() { return frame_shape{.width = 2, .height = 2}; }

[[nodiscard]] frame_pool make_pool(pool_options options) {
  auto made = frame_pool::create(options);
  EXPECT_TRUE(made.has_value());
  return std::move(made).take_value();
}

}  // namespace

TEST(VideoPoolThreads, TwoThreadsAcquireAndReleaseWithoutBreakingTheInvariants) {
  auto pool = make_pool(pool_options{.max_bytes = kSmallFrameBytes * 4,
                                     .max_buffers = 4});
  constexpr int kPerThread = 500;
  constexpr int kThreads = 2;

  const auto work = [&pool] {
    for (int i = 0; i < kPerThread; ++i) {
      auto got = pool.acquire(pixel_format::rgba8, small_shape());
      ASSERT_TRUE(got.has_value());
      auto held = std::move(got).take_value();
      // Released here, on this thread, by the pool's deleter.
    }
  };
  std::vector<std::thread> threads;
  threads.reserve(kThreads);
  for (int i = 0; i < kThreads; ++i) {
    threads.emplace_back(work);
  }
  for (auto& thread : threads) {
    thread.join();
  }

  // After a join every read is exact, whatever the interleaving was.
  EXPECT_EQ(pool.live_count(), std::size_t{0});
  EXPECT_LE(pool.free_count() + pool.live_count(), pool.max_buffers());
  EXPECT_LE(pool.free_bytes(), pool.max_bytes());
  EXPECT_EQ(pool.created() + pool.reuses(),
            static_cast<std::size_t>(kPerThread * kThreads));
}

TEST(VideoPoolThreads, ABufferReleasedOnAnotherThreadComesBackToThePool) {
  // The case the old contract could not cover: the last holder decides the
  // thread, so the release happens somewhere the acquirer never chose.
  auto pool = make_pool(pool_options{.max_bytes = kSmallFrameBytes * 4,
                                     .max_buffers = 4});
  auto acquired = pool.acquire(pixel_format::rgba8, small_shape());
  ASSERT_TRUE(acquired.has_value());
  std::shared_ptr<qcore::video::frame> held = std::move(acquired).take_value();
  const void* address = held->bytes().data();
  EXPECT_EQ(pool.live_count(), std::size_t{1});

  std::thread releaser([frame = std::move(held)]() mutable { frame.reset(); });
  releaser.join();

  EXPECT_EQ(pool.live_count(), std::size_t{0});
  EXPECT_EQ(pool.free_count(), std::size_t{1});
  EXPECT_EQ(pool.free_bytes(), kSmallFrameBytes);

  // And it is the same memory, which is the only reason the pool exists.
  const auto again = pool.acquire(pixel_format::rgba8, small_shape());
  ASSERT_TRUE(again.has_value());
  EXPECT_EQ(static_cast<const void*>(again.value()->bytes().data()), address);
  EXPECT_EQ(pool.created(), std::size_t{1});
  EXPECT_EQ(pool.reuses(), std::size_t{1});
}

TEST(VideoPoolThreads, ConcurrentAcquireNeverExceedsTheBudget) {
  // Four threads on a pool that can hold two small frames: the budget has to
  // hold under any interleaving, and every refusal has to leave the pool as it
  // found it.
  auto pool = make_pool(pool_options{.max_bytes = kSmallFrameBytes * 2,
                                     .max_buffers = 2});
  constexpr int kPerThread = 200;
  std::atomic<int> refusals{0};

  const auto work = [&pool, &refusals] {
    for (int i = 0; i < kPerThread; ++i) {
      auto got = pool.acquire(pixel_format::rgba8, small_shape());
      if (!got.has_value()) {
        ++refusals;
        continue;
      }
      auto held = std::move(got).take_value();
      EXPECT_LE(pool.live_count(), pool.max_buffers());
    }
  };
  std::vector<std::thread> threads;
  threads.reserve(4);
  for (int i = 0; i < 4; ++i) {
    threads.emplace_back(work);
  }
  for (auto& thread : threads) {
    thread.join();
  }

  EXPECT_EQ(pool.live_count(), std::size_t{0});
  EXPECT_LE(pool.free_bytes(), pool.max_bytes());
  EXPECT_LE(pool.free_count(), pool.max_buffers());
  EXPECT_EQ(pool.created() + pool.reuses(),
            static_cast<std::size_t>(kPerThread * 4 - refusals.load()));
}
