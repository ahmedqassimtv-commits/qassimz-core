// qcore-video decode scheduler tests (video Stage A).
//
// The three things this stage promises are asserted here one at a time: the
// order requests leave in, the order frames come back in, and the timestamp
// each frame carries. The numbers are the time base's arithmetic: 254,016,000
// ticks per second, so one second at 24/1 is 254016000000 ticks and 1001
// seconds at 30000/1001 is 254270016000000.
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/media/frame.hpp"
#include "qcore/media/time.hpp"
#include "qcore/result.hpp"
#include "qcore/video/errors.hpp"
#include "qcore/video/frame.hpp"
#include "qcore/video/request.hpp"
#include "qcore/video/scheduler.hpp"

namespace {

using qcore::media::pixel_format;
using qcore::media::rational_rate;
using qcore::video::decode_scheduler;
using qcore::video::frame;
using qcore::video::frame_request;
using qcore::video::frame_response;
using qcore::video::frame_shape;
using qcore::video::scheduler_options;

// One mebibyte, spelled so no signed left shift appears in the tests
// (bugprone-signed-bitwise is an error in this project's clang-tidy gate).
constexpr std::size_t kMiB = 1048576;

constexpr std::int64_t kOneSecondAt24 = 254016000000LL;
// 1001 seconds of ticks, which is 30000 frames at 30000/1001 and 60000 frames
// at 60000/1001.
constexpr std::int64_t kOneThousandOneSeconds = 254270016000000LL;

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

[[nodiscard]] frame_request request_of(std::uint64_t request_id,
                                       std::int64_t frame_number,
                                       frame_shape shape,
                                       rational_rate rate = rational_rate{.num = 24, .den = 1},
                                       std::uint64_t sequence_id = 1) {
  return frame_request{.request_id = request_id,
                       .sequence_id = sequence_id,
                       .frame_number = frame_number,
                       .rate = rate,
                       .format = pixel_format::rgba8,
                       .shape = shape};
}

// The response a correct worker builds, through the module's own builder.
[[nodiscard]] frame_response answer_for(const frame_request& request) {
  const auto made = qcore::video::make_response(request, make_frame(request.shape));
  EXPECT_TRUE(made.has_value());
  if (!made.has_value()) {
    return frame_response{};
  }
  return made.value();
}

// The code of a refusal. A call that returned a value instead is reported as a
// failure rather than read through error(), which would abort the whole binary
// and hide the tests after it.
// A value the test needs. The check is a real early return rather than an
// ASSERT_TRUE followed by value(), which is the shape
// bugprone-unchecked-optional-access cannot see through; the analysis is right
// to insist, so the tests check instead of suppressing.
template <typename T>
[[nodiscard]] T required(const std::optional<T>& maybe, const char* what) {
  if (!maybe.has_value()) {
    ADD_FAILURE() << "expected " << what;
    return T{};
  }
  return *maybe;
}

template <typename T>
[[nodiscard]] int refusal_code(const qcore::result<T>& refused) {
  if (refused.has_value()) {
    ADD_FAILURE() << "expected a refusal, and the call returned a value";
    return 0;
  }
  return refused.error().code;
}

// A scheduler with options a test expects to be usable. create() refuses an
// unusable configuration, and the two tests that check that call create()
// directly.
[[nodiscard]] decode_scheduler make_scheduler(scheduler_options options) {
  auto made = decode_scheduler::create(options);
  EXPECT_TRUE(made.has_value());
  return std::move(made).take_value();
}

[[nodiscard]] scheduler_options options_for(std::size_t cache_bytes,
                                            std::size_t max_in_flight) {
  return scheduler_options{.cache_bytes = cache_bytes,
                           .max_in_flight = max_in_flight,
                           .max_pending = qcore::video::kMaxPendingRequests};
}

}  // namespace

TEST(VideoScheduler, HandsRequestsOutInFrameOrder) {
  // Submitted 3, 2, 1 and handed out 1, 2, 3.
  auto scheduler = make_scheduler(options_for(kMiB, 4));
  ASSERT_TRUE(scheduler.submit(request_of(103, 3, small_shape())).has_value());
  ASSERT_TRUE(scheduler.submit(request_of(102, 2, small_shape())).has_value());
  ASSERT_TRUE(scheduler.submit(request_of(101, 1, small_shape())).has_value());
  const auto first = required(scheduler.next_request(), "frame 1");
  const auto second = required(scheduler.next_request(), "frame 2");
  const auto third = required(scheduler.next_request(), "frame 3");
  EXPECT_EQ(first.frame_number, 1);
  EXPECT_EQ(second.frame_number, 2);
  EXPECT_EQ(third.frame_number, 3);
  EXPECT_FALSE(scheduler.next_request().has_value());
}

TEST(VideoScheduler, StopsHandingOutAtMaxInFlight) {
  auto scheduler = make_scheduler(options_for(kMiB, 2));
  ASSERT_TRUE(scheduler.submit(request_of(1, 1, small_shape())).has_value());
  ASSERT_TRUE(scheduler.submit(request_of(2, 2, small_shape())).has_value());
  ASSERT_TRUE(scheduler.submit(request_of(3, 3, small_shape())).has_value());
  ASSERT_TRUE(scheduler.next_request().has_value());
  ASSERT_TRUE(scheduler.next_request().has_value());
  EXPECT_EQ(scheduler.in_flight(), std::size_t{2});
  EXPECT_FALSE(scheduler.next_request().has_value());
  // One delivery frees one place.
  const auto third = request_of(3, 3, small_shape());
  ASSERT_TRUE(scheduler.deliver(answer_for(request_of(2, 2, small_shape()))).has_value());
  const auto next = required(scheduler.next_request(), "frame 3");
  EXPECT_EQ(next.frame_number, 3);
  EXPECT_EQ(next.request_id, third.request_id);
}

TEST(VideoScheduler, HoldsALaterFrameUntilTheEarlierOneArrives) {
  auto scheduler = make_scheduler(options_for(kMiB, 4));
  const auto one = request_of(1, 1, small_shape());
  const auto two = request_of(2, 2, small_shape());
  ASSERT_TRUE(scheduler.submit(one).has_value());
  ASSERT_TRUE(scheduler.submit(two).has_value());
  ASSERT_TRUE(scheduler.next_request().has_value());
  ASSERT_TRUE(scheduler.next_request().has_value());
  // Frame 2 finishes first; frame 1 is still in flight, so nothing is ready.
  ASSERT_TRUE(scheduler.deliver(answer_for(two)).has_value());
  EXPECT_EQ(scheduler.ready(), std::size_t{1});
  EXPECT_FALSE(scheduler.take_ready().has_value());
  ASSERT_TRUE(scheduler.deliver(answer_for(one)).has_value());
  const auto first = required(scheduler.take_ready(), "frame 1");
  const auto second = required(scheduler.take_ready(), "frame 2");
  EXPECT_EQ(first.frame_number, 1);
  EXPECT_EQ(second.frame_number, 2);
}

TEST(VideoScheduler, AnswersACachedFrameWithoutHandingItOut) {
  auto scheduler = make_scheduler(options_for(kMiB, 4));
  const auto first = request_of(1, 1, small_shape());
  ASSERT_TRUE(scheduler.submit(first).has_value());
  ASSERT_TRUE(scheduler.next_request().has_value());
  ASSERT_TRUE(scheduler.deliver(answer_for(first)).has_value());
  ASSERT_TRUE(scheduler.take_ready().has_value());
  ASSERT_EQ(scheduler.cache().count(), std::size_t{1});
  // The same frame again: ready at once, and the decoder is never asked.
  const auto again = request_of(2, 1, small_shape());
  ASSERT_TRUE(scheduler.submit(again).has_value());
  EXPECT_EQ(scheduler.ready(), std::size_t{1});
  EXPECT_FALSE(scheduler.next_request().has_value());
  const auto ready = required(scheduler.take_ready(), "the cached frame");
  EXPECT_EQ(ready.request_id, 2U);
  EXPECT_EQ(ready.frame_number, 1);
}

TEST(VideoScheduler, RefusesADuplicateFrameNumber) {
  auto scheduler = make_scheduler(options_for(kMiB, 4));
  ASSERT_TRUE(scheduler.submit(request_of(1, 1, small_shape())).has_value());
  EXPECT_EQ(refusal_code(scheduler.submit(request_of(2, 1, small_shape()))),
            qcore::video::errors::kVideoDuplicateRequest);
  EXPECT_EQ(scheduler.pending(), std::size_t{1});
}

TEST(VideoScheduler, RefusesADuplicateRequestId) {
  auto scheduler = make_scheduler(options_for(kMiB, 4));
  ASSERT_TRUE(scheduler.submit(request_of(7, 1, small_shape())).has_value());
  EXPECT_EQ(refusal_code(scheduler.submit(request_of(7, 2, small_shape()))),
            qcore::video::errors::kVideoDuplicateRequest);
  EXPECT_EQ(scheduler.pending(), std::size_t{1});
}

TEST(VideoScheduler, RefusesAnUnusableRate) {
  auto scheduler = make_scheduler(options_for(kMiB, 4));
  const auto refused = scheduler.submit(
      request_of(1, 1, small_shape(), rational_rate{.num = 0, .den = 1}));
  EXPECT_EQ(refusal_code(refused), qcore::video::errors::kVideoInvalidRate);
  EXPECT_EQ(scheduler.pending(), std::size_t{0});
}

TEST(VideoScheduler, RefusesANegativeFrameNumber) {
  auto scheduler = make_scheduler(options_for(kMiB, 4));
  EXPECT_EQ(refusal_code(scheduler.submit(request_of(1, -1, small_shape()))),
            qcore::video::errors::kVideoInvalidFrameNumber);
}

TEST(VideoScheduler, RefusesAResponseThatIsNotInFlight) {
  // Submitted but never handed out: there is no outstanding request to answer.
  auto scheduler = make_scheduler(options_for(kMiB, 4));
  const auto one = request_of(1, 1, small_shape());
  ASSERT_TRUE(scheduler.submit(one).has_value());
  EXPECT_EQ(refusal_code(scheduler.deliver(answer_for(one))),
            qcore::video::errors::kVideoUnknownRequest);
  EXPECT_EQ(scheduler.pending(), std::size_t{1});
}

TEST(VideoScheduler, RefusesATimestampTheRateDoesNotProduce) {
  auto scheduler = make_scheduler(options_for(kMiB, 4));
  const auto one = request_of(1, 2, small_shape());
  ASSERT_TRUE(scheduler.submit(one).has_value());
  ASSERT_TRUE(scheduler.next_request().has_value());
  frame_response wrong = answer_for(one);
  wrong.presentation_ticks += 1;
  EXPECT_EQ(refusal_code(scheduler.deliver(wrong)),
            qcore::video::errors::kVideoTimestampMismatch);
  // The request is still in flight, so the right answer is still accepted.
  EXPECT_EQ(scheduler.in_flight(), std::size_t{1});
  EXPECT_TRUE(scheduler.deliver(answer_for(one)).has_value());
}

TEST(VideoScheduler, RefusesAnImageOfAnotherShape) {
  auto scheduler = make_scheduler(options_for(kMiB, 4));
  const auto one = request_of(1, 1, small_shape());
  ASSERT_TRUE(scheduler.submit(one).has_value());
  ASSERT_TRUE(scheduler.next_request().has_value());
  frame_response wrong = answer_for(one);
  wrong.image = make_frame(large_shape());
  EXPECT_EQ(refusal_code(scheduler.deliver(wrong)),
            qcore::video::errors::kVideoResponseMismatch);
}

TEST(VideoScheduler, RefusesASecondSequence) {
  auto scheduler = make_scheduler(options_for(kMiB, 4));
  ASSERT_TRUE(scheduler.submit(request_of(1, 1, small_shape())).has_value());
  EXPECT_EQ(refusal_code(scheduler.submit(
                request_of(2, 1, small_shape(), rational_rate{.num = 24, .den = 1}, 2))),
            qcore::video::errors::kVideoSequenceMismatch);
  EXPECT_EQ(scheduler.pending(), std::size_t{1});
}

TEST(VideoScheduler, TimestampsAreExactAtEachRate) {
  const auto at24 = qcore::video::ticks_for_frame(24, rational_rate{.num = 24, .den = 1});
  const auto at25 = qcore::video::ticks_for_frame(25, rational_rate{.num = 25, .den = 1});
  const auto at30 = qcore::video::ticks_for_frame(30000, rational_rate{.num = 30000, .den = 1001});
  const auto at60 = qcore::video::ticks_for_frame(60000, rational_rate{.num = 60000, .den = 1001});
  ASSERT_TRUE(at24.has_value());
  ASSERT_TRUE(at25.has_value());
  ASSERT_TRUE(at30.has_value());
  ASSERT_TRUE(at60.has_value());
  EXPECT_EQ(at24.value(), kOneSecondAt24);
  EXPECT_EQ(at25.value(), kOneSecondAt24);
  EXPECT_EQ(at30.value(), kOneThousandOneSeconds);
  EXPECT_EQ(at60.value(), kOneThousandOneSeconds);
  // The pair round-trips: a timestamp comes back as the frame it belongs to.
  const auto back24 = qcore::media::ticks_to_frames(at24.value(), rational_rate{.num = 24, .den = 1});
  const auto back30 = qcore::media::ticks_to_frames(at30.value(), rational_rate{.num = 30000, .den = 1001});
  ASSERT_TRUE(back24.has_value());
  ASSERT_TRUE(back30.has_value());
  EXPECT_EQ(back24.value(), 24);
  EXPECT_EQ(back30.value(), 30000);
}

TEST(VideoScheduler, TakesFramesInOrderWhenTheyFinishOutOfOrder) {
  auto scheduler = make_scheduler(options_for(kMiB, 4));
  const auto one = request_of(1, 1, small_shape());
  const auto two = request_of(2, 2, small_shape());
  const auto three = request_of(3, 3, small_shape());
  ASSERT_TRUE(scheduler.submit(one).has_value());
  ASSERT_TRUE(scheduler.submit(two).has_value());
  ASSERT_TRUE(scheduler.submit(three).has_value());
  ASSERT_TRUE(scheduler.next_request().has_value());
  ASSERT_TRUE(scheduler.next_request().has_value());
  ASSERT_TRUE(scheduler.next_request().has_value());
  ASSERT_TRUE(scheduler.deliver(answer_for(three)).has_value());
  ASSERT_TRUE(scheduler.deliver(answer_for(one)).has_value());
  ASSERT_TRUE(scheduler.deliver(answer_for(two)).has_value());
  const auto first = required(scheduler.take_ready(), "frame 1");
  const auto second = required(scheduler.take_ready(), "frame 2");
  const auto third = required(scheduler.take_ready(), "frame 3");
  EXPECT_EQ(first.frame_number, 1);
  EXPECT_EQ(second.frame_number, 2);
  EXPECT_EQ(third.frame_number, 3);
  EXPECT_FALSE(scheduler.take_ready().has_value());
}

TEST(VideoScheduler, ACacheRefusalDoesNotLoseTheFrame) {
  // A 64-byte frame cannot fit a 16-byte cache, so the cache refuses it; the
  // delivery still succeeds and the frame is still handed back.
  auto scheduler = make_scheduler(options_for(16, 4));
  const auto one = request_of(1, 1, large_shape());
  ASSERT_TRUE(scheduler.submit(one).has_value());
  ASSERT_TRUE(scheduler.next_request().has_value());
  ASSERT_TRUE(scheduler.deliver(answer_for(one)).has_value());
  EXPECT_EQ(scheduler.cache().count(), std::size_t{0});
  const auto ready = required(scheduler.take_ready(), "the delivered frame");
  EXPECT_EQ(ready.frame_number, 1);
}

TEST(VideoScheduler, ADeliveryCommitsTheFrameToTheCacheFirst) {
  // deliver() stores the frame before it releases the request, so the cache and
  // the caller hold the same frame rather than two copies of it.
  auto scheduler = make_scheduler(options_for(kMiB, 4));
  const auto one = request_of(1, 1, small_shape());
  ASSERT_TRUE(scheduler.submit(one).has_value());
  ASSERT_TRUE(scheduler.next_request().has_value());
  ASSERT_TRUE(scheduler.deliver(answer_for(one)).has_value());
  EXPECT_EQ(scheduler.cache().count(), std::size_t{1});
  EXPECT_EQ(scheduler.in_flight(), std::size_t{0});
  const auto ready = required(scheduler.take_ready(), "the delivered frame");
  EXPECT_EQ(ready.frame_number, 1);
  // The frame is stored under the key the request asked for, which is what a
  // later submit() of the same frame is answered from instead of decoding it
  // again.
  EXPECT_TRUE(scheduler.cache().contains(qcore::video::key_for(one)));
}

TEST(VideoScheduler, ADeliveryReleasesTheRequestOnlyOnce) {
  // The other half of the ordering: the request leaves the in-flight set after
  // the commit and exactly once. A refused cache insert is the case where the
  // two could disagree, so it is the case that is pinned: the frame is still
  // delivered, the cache holds nothing, and a second delivery of the same
  // response is an unknown request rather than a second frame.
  auto scheduler = make_scheduler(options_for(16, 4));
  const auto one = request_of(1, 1, large_shape());
  ASSERT_TRUE(scheduler.submit(one).has_value());
  ASSERT_TRUE(scheduler.next_request().has_value());
  EXPECT_EQ(scheduler.in_flight(), std::size_t{1});
  const auto answer = answer_for(one);
  ASSERT_TRUE(scheduler.deliver(answer).has_value());
  EXPECT_EQ(scheduler.in_flight(), std::size_t{0});
  EXPECT_EQ(scheduler.ready(), std::size_t{1});
  EXPECT_EQ(scheduler.cache().count(), std::size_t{0});
  EXPECT_EQ(refusal_code(scheduler.deliver(answer)),
            qcore::video::errors::kVideoUnknownRequest);
  const auto ready = required(scheduler.take_ready(), "the delivered frame");
  EXPECT_EQ(ready.frame_number, 1);
}

TEST(VideoScheduler, CountsWhatItHolds) {
  auto scheduler = make_scheduler(options_for(kMiB, 4));
  ASSERT_TRUE(scheduler.submit(request_of(1, 1, small_shape())).has_value());
  ASSERT_TRUE(scheduler.submit(request_of(2, 2, small_shape())).has_value());
  ASSERT_TRUE(scheduler.submit(request_of(3, 3, small_shape())).has_value());
  ASSERT_TRUE(scheduler.next_request().has_value());
  ASSERT_TRUE(scheduler.next_request().has_value());
  EXPECT_EQ(scheduler.pending(), std::size_t{1});
  EXPECT_EQ(scheduler.in_flight(), std::size_t{2});
  EXPECT_EQ(scheduler.ready(), std::size_t{0});
}

TEST(VideoScheduler, AnswersAHitWithTheTimestampOfTheRate) {
  // A cached frame answered at 30000/1001 still carries that rate's timestamp,
  // because the scheduler computes it from the request, never from the cache.
  const rational_rate ntsc{.num = 30000, .den = 1001};
  auto scheduler = make_scheduler(options_for(kMiB, 4));
  const auto first = request_of(1, 30000, small_shape(), ntsc);
  ASSERT_TRUE(scheduler.submit(first).has_value());
  ASSERT_TRUE(scheduler.next_request().has_value());
  ASSERT_TRUE(scheduler.deliver(answer_for(first)).has_value());
  ASSERT_TRUE(scheduler.take_ready().has_value());
  const auto again = request_of(2, 30000, small_shape(), ntsc);
  ASSERT_TRUE(scheduler.submit(again).has_value());
  const auto ready = required(scheduler.take_ready(), "the cached frame");
  EXPECT_EQ(ready.presentation_ticks, kOneThousandOneSeconds);
}

TEST(VideoScheduler, RefusesARequestPastThePendingLimit) {
  const scheduler_options options{.cache_bytes = kMiB, .max_in_flight = 4, .max_pending = 2};
  auto scheduler = make_scheduler(options);
  ASSERT_TRUE(scheduler.submit(request_of(1, 1, small_shape())).has_value());
  ASSERT_TRUE(scheduler.submit(request_of(2, 2, small_shape())).has_value());
  EXPECT_EQ(refusal_code(scheduler.submit(request_of(3, 3, small_shape()))),
            qcore::video::errors::kVideoPendingLimitReached);
  EXPECT_EQ(scheduler.pending(), std::size_t{2});
}

TEST(VideoScheduler, RefusesAZeroMaxInFlight) {
  // A scheduler that can never hand out work is a misconfiguration, and it is
  // refused where it is created rather than by silently never returning a
  // request.
  const auto made = decode_scheduler::create(
      scheduler_options{.cache_bytes = kMiB, .max_in_flight = 0, .max_pending = 16});
  EXPECT_EQ(refusal_code(made), qcore::video::errors::kVideoInvalidSchedulerOptions);
}

TEST(VideoScheduler, RefusesAZeroPendingLimit) {
  const auto made = decode_scheduler::create(
      scheduler_options{.cache_bytes = kMiB, .max_in_flight = 4, .max_pending = 0});
  EXPECT_EQ(refusal_code(made), qcore::video::errors::kVideoInvalidSchedulerOptions);
}
