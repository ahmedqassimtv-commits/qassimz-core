// qcore-video decode backend and driver tests (video Stage B).
//
// Every test here drives the real scheduler through the real reference backend
// via the driver: nothing in this file mocks the scheduler, so what is asserted
// is what a host would see. The three cases the seam exists to make visible are
// one test each: a backend that answers out of order, a backend whose timestamp
// is wrong, and a backend that dies without reporting a terminal state.
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/media/frame.hpp"
#include "qcore/media/time.hpp"
#include "qcore/result.hpp"
#include "qcore/video/backend.hpp"
#include "qcore/video/driver.hpp"
#include "qcore/video/errors.hpp"
#include "qcore/video/frame.hpp"
#include "qcore/video/request.hpp"

namespace {

using qcore::media::pixel_format;
using qcore::media::rational_rate;
using qcore::video::backend_state;
using qcore::video::decode_backend;
using qcore::video::decode_driver;
using qcore::video::frame;
using qcore::video::frame_request;
using qcore::video::frame_response;
using qcore::video::frame_shape;
using qcore::video::reference_fault;
using qcore::video::reference_options;
using qcore::video::scheduler_options;

constexpr std::size_t kMiB = 1048576;

[[nodiscard]] frame_shape small_shape() { return frame_shape{.width = 2, .height = 2}; }

[[nodiscard]] frame_request request_of(std::uint64_t request_id,
                                       std::int64_t frame_number,
                                       frame_shape shape = small_shape()) {
  return frame_request{.request_id = request_id,
                       .sequence_id = 7,
                       .frame_number = frame_number,
                       .rate = rational_rate{.num = 24, .den = 1},
                       .format = pixel_format::rgba8,
                       .shape = shape};
}

// A value the test needs. A real early return rather than ASSERT_TRUE
// followed by value(), which is the shape bugprone-unchecked-optional-access
// cannot see through.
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

[[nodiscard]] decode_driver make_driver(scheduler_options options) {
  auto made = decode_driver::create(options);
  EXPECT_TRUE(made.has_value());
  return std::move(made).take_value();
}

[[nodiscard]] scheduler_options options_for(std::size_t cache_bytes,
                                            std::size_t max_in_flight) {
  return scheduler_options{.cache_bytes = cache_bytes,
                           .max_in_flight = max_in_flight,
                           .max_pending = qcore::video::kMaxPendingRequests};
}

// The byte the reference backend's pattern puts at `offset` in a frame, which
// is how a test recognises a frame the backend produced rather than one that
// merely has the right shape.
[[nodiscard]] std::byte pattern_byte(std::int64_t frame_number, std::size_t offset) {
  return static_cast<std::byte>(
      (static_cast<std::uint64_t>(frame_number) * 31U + offset) & 0xFFU);
}

}  // namespace

TEST(VideoBackend, DrivesASequenceThroughTheRealScheduler) {
  // Four requests in, four frames out in order, each carrying the pattern the
  // backend wrote for that frame number: the pipe is end to end, not a
  // size-matching coincidence.
  auto driver = make_driver(options_for(kMiB, 2));
  auto backend = qcore::video::make_reference_backend();
  ASSERT_TRUE(backend != nullptr);
  for (std::int64_t frame_number = 0; frame_number < 4; ++frame_number) {
    ASSERT_TRUE(driver.submit(request_of(static_cast<std::uint64_t>(frame_number) + 1,
                                         frame_number))
                    .has_value());
  }
  // Two in flight at a time, so this takes two pumps to drain.
  for (int pump = 0; pump < 4; ++pump) {
    ASSERT_TRUE(driver.pump(*backend).has_value());
  }
  for (std::int64_t frame_number = 0; frame_number < 4; ++frame_number) {
    const auto taken = required(driver.take_ready(), "the next frame");
    EXPECT_EQ(taken.frame_number, frame_number);
    ASSERT_TRUE(taken.image != nullptr);
    EXPECT_EQ(taken.image->bytes()[3], pattern_byte(frame_number, 3));
  }
  EXPECT_FALSE(driver.take_ready().has_value());
  EXPECT_EQ(driver.scheduler().cache().count(), std::size_t{4});
}

TEST(VideoBackend, HoldsOutOfOrderFramesUntilTheSequenceCatchesUp) {
  // The backend answers newest first. The caller still sees 0, 1, 2: the
  // scheduler holds a frame that finished early while a lower-numbered request
  // is outstanding, which is what makes a sequence out of a set.
  auto driver = make_driver(options_for(kMiB, 4));
  auto backend = qcore::video::make_reference_backend(
      reference_options{.fault = reference_fault::reverse_order});
  for (std::int64_t frame_number = 0; frame_number < 3; ++frame_number) {
    ASSERT_TRUE(driver.submit(request_of(static_cast<std::uint64_t>(frame_number) + 1,
                                         frame_number))
                    .has_value());
  }
  ASSERT_TRUE(driver.pump(*backend).has_value());
  // All three arrived, out of order, and the first one the caller may take is
  // still frame 0.
  const auto first = required(driver.take_ready(), "the first frame");
  EXPECT_EQ(first.frame_number, 0);
  const auto second = required(driver.take_ready(), "the second frame");
  EXPECT_EQ(second.frame_number, 1);
  const auto third = required(driver.take_ready(), "the third frame");
  EXPECT_EQ(third.frame_number, 2);
}

TEST(VideoBackend, RefusesAWrongTimestampThroughTheDriver) {
  // The scheduler owns the timestamp, so a backend one tick late is refused
  // and the driver passes that refusal up with its own code.
  auto driver = make_driver(options_for(kMiB, 4));
  auto backend = qcore::video::make_reference_backend(
      reference_options{.fault = reference_fault::wrong_timestamp});
  ASSERT_TRUE(driver.submit(request_of(1, 0)).has_value());
  EXPECT_EQ(refusal_code(driver.pump(*backend)),
            qcore::video::errors::kVideoTimestampMismatch);
}

TEST(VideoBackend, SurfacesABackendThatDiesMidSequence) {
  // Two frames arrive, then the backend stops accepting work and answers
  // nothing, without ever reporting ended or failed. No clock is involved: the
  // driver sees that it has stopped taking work while its requests are
  // unanswered and reports the broken contract.
  auto driver = make_driver(options_for(kMiB, 4));
  auto backend = qcore::video::make_reference_backend(
      reference_options{.fault = reference_fault::stop_silently_after_two});
  for (std::int64_t frame_number = 0; frame_number < 3; ++frame_number) {
    ASSERT_TRUE(driver.submit(request_of(static_cast<std::uint64_t>(frame_number) + 1,
                                         frame_number))
                    .has_value());
  }
  EXPECT_EQ(refusal_code(driver.pump(*backend)),
            qcore::video::errors::kVideoBackendStalled);
  // The two frames it did finish are still the caller's, in order.
  const auto first = required(driver.take_ready(), "the first frame");
  EXPECT_EQ(first.frame_number, 0);
  const auto second = required(driver.take_ready(), "the second frame");
  EXPECT_EQ(second.frame_number, 1);
}

TEST(VideoBackend, SurfacesABackendThatEndsWithRequestsOutstanding) {
  // One frame, then ended, with two requests it was given unanswered: an end
  // that would hand the caller a truncated sequence.
  auto driver = make_driver(options_for(kMiB, 4));
  auto backend = qcore::video::make_reference_backend(
      reference_options{.fault = reference_fault::end_early});
  for (std::int64_t frame_number = 0; frame_number < 3; ++frame_number) {
    ASSERT_TRUE(driver.submit(request_of(static_cast<std::uint64_t>(frame_number) + 1,
                                         frame_number))
                    .has_value());
  }
  EXPECT_EQ(refusal_code(driver.pump(*backend)),
            qcore::video::errors::kVideoBackendEndedEarly);
}

TEST(VideoBackend, SurfacesABackendFailureWithItsOwnCode) {
  // A backend that reports failed is surfaced with the backend's own code in
  // the driver's text, so a log line names what the decoder said.
  auto driver = make_driver(options_for(kMiB, 4));
  auto backend = qcore::video::make_reference_backend(
      reference_options{.fault = reference_fault::fail_after_one, .fault_code = 4207});
  for (std::int64_t frame_number = 0; frame_number < 2; ++frame_number) {
    ASSERT_TRUE(driver.submit(request_of(static_cast<std::uint64_t>(frame_number) + 1,
                                         frame_number))
                    .has_value());
  }
  auto pumped = driver.pump(*backend);
  ASSERT_FALSE(pumped.has_value());
  EXPECT_EQ(pumped.error().code, qcore::video::errors::kVideoBackendFailed);
  EXPECT_NE(pumped.error().message.find("4207"), std::string::npos);
}

TEST(VideoBackend, ARefusedSubmitLeavesNothingInFlight) {
  // The refusal path, and the test worth more than the fix it guards: a backend
  // that refuses a request must not leave that request counted as in flight,
  // because the next pump would read the residue as a stalled backend (14015)
  // and blame the backend for a bookkeeping leak.
  auto driver = make_driver(options_for(kMiB, 4));
  auto backend = qcore::video::make_reference_backend(
      reference_options{.fault = reference_fault::end_early});
  ASSERT_TRUE(driver.submit(request_of(1, 0)).has_value());
  // One frame, then the backend ends with nothing outstanding: a clean end.
  ASSERT_TRUE(driver.pump(*backend).has_value());
  ASSERT_EQ(backend->status().state, backend_state::ended);

  ASSERT_TRUE(driver.submit(request_of(2, 1)).has_value());
  // The scheduler hands the request to a backend that has ended, and the
  // backend refuses it.
  EXPECT_EQ(refusal_code(driver.pump(*backend)),
            qcore::video::errors::kVideoBackendRefused);
  // The refusal is a no-op on the pipeline: nothing in flight, and the request
  // is back in the queue rather than lost.
  EXPECT_EQ(driver.scheduler().in_flight(), std::size_t{0});
  EXPECT_EQ(driver.scheduler().pending(), std::size_t{1});
  // And the next pump reports the refusal again, not a false stall.
  EXPECT_EQ(refusal_code(driver.pump(*backend)),
            qcore::video::errors::kVideoBackendRefused);
  EXPECT_EQ(driver.scheduler().in_flight(), std::size_t{0});
}

TEST(VideoBackend, AFinishedBackendIsNotAskedForMore) {
  // Once the sequence has ended, submit() is refused rather than queued behind
  // a state that will never change.
  auto driver = make_driver(options_for(kMiB, 4));
  auto backend = qcore::video::make_reference_backend(
      reference_options{.fault = reference_fault::end_early});
  ASSERT_TRUE(driver.submit(request_of(1, 0)).has_value());
  // The single request is answered and then the backend ends with nothing
  // outstanding, which is a clean end rather than an early one.
  ASSERT_TRUE(driver.pump(*backend).has_value());
  EXPECT_EQ(refusal_code(backend->submit(request_of(2, 1))),
            qcore::video::errors::kVideoBackendRefused);
  EXPECT_EQ(backend->status().state, backend_state::ended);
}
