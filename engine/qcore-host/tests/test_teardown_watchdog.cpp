// Tests for detail::teardown_watchdog (Issue #28): the watchdog fires
// with the current step name when a teardown step blocks past the
// deadline, and cancels without effect (promptly, no action) when the
// teardown finishes normally. The code under test is portable, but this
// file runs on Windows only: it is compiled into qcore-host-tests, which
// the root CMakeLists.txt adds only under if(WIN32).
#include "gtest/gtest.h"

#include <atomic>
#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>

#include "teardown_watchdog.hpp"

namespace {

using qcore::host::detail::teardown_watchdog;
using namespace std::chrono_literals;

TEST(TeardownWatchdog, FiresWithCurrentStepWhenStepBlocks) {
  std::atomic<bool> fired{false};
  std::string fired_step;
  teardown_watchdog watchdog(100ms, [&](const char* step) {
    fired_step = step;
    fired.store(true, std::memory_order_release);
  });
  watchdog.start();
  watchdog.set_step("webview_close");
  // Simulate a blocked teardown step: never call finish() until the
  // watchdog has fired.
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (!fired.load(std::memory_order_acquire) &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(5ms);
  }
  EXPECT_TRUE(fired.load(std::memory_order_acquire));
  EXPECT_EQ(fired_step, "webview_close");
  EXPECT_TRUE(watchdog.fired());
  watchdog.finish();  // joins the already-fired thread cleanly
}

TEST(TeardownWatchdog, MultiStepTailNamesTheStepThatBlocks) {
  // REG-203 shape: ONE watchdog armed for a whole tail of named steps (the
  // ordered path's steps, the post-loop tail, the destructor body) instead of
  // one watchdog per step. Steps that finish must not be reported; the step
  // that blocks is the one named in the failure report, which is what makes
  // the record say where the teardown died.
  std::atomic<bool> fired{false};
  std::string fired_step;
  teardown_watchdog watchdog(100ms, [&](const char* step) {
    fired_step = step;
    fired.store(true, std::memory_order_release);
  });
  ASSERT_TRUE(watchdog.start());
  watchdog.set_step("save_state");
  watchdog.set_step("worker_stop");
  watchdog.set_step("webview_close");
  // The blocked step: nothing after this reports progress, so the watchdog
  // must name it.
  watchdog.set_step("storage_shutdown_after_loop");
  const auto deadline = std::chrono::steady_clock::now() + 5s;
  while (!fired.load(std::memory_order_acquire) &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(5ms);
  }
  EXPECT_TRUE(fired.load(std::memory_order_acquire));
  EXPECT_EQ(fired_step, "storage_shutdown_after_loop");
  watchdog.finish();
}

TEST(TeardownWatchdog, CancelsWithoutEffectWhenTeardownFinishes) {
  std::atomic<bool> fired{false};
  teardown_watchdog watchdog(200ms, [&](const char*) {
    fired.store(true, std::memory_order_release);
  });
  watchdog.start();
  watchdog.set_step("save_state");
  watchdog.set_step("webview_close");
  const auto start = std::chrono::steady_clock::now();
  watchdog.finish();
  const auto elapsed = std::chrono::steady_clock::now() - start;
  // finish() returns on notification, not on the 200ms deadline.
  EXPECT_LT(elapsed, 100ms);
  EXPECT_FALSE(fired.load(std::memory_order_acquire));
  EXPECT_FALSE(watchdog.fired());
  // Give a wrongly-surviving thread a chance to fire late: it must not.
  std::this_thread::sleep_for(250ms);
  EXPECT_FALSE(fired.load(std::memory_order_acquire));
}

TEST(TeardownWatchdog, ZeroDeadlineDisables) {
  std::atomic<bool> fired{false};
  teardown_watchdog watchdog(0ms, [&](const char*) {
    fired.store(true, std::memory_order_release);
  });
  watchdog.start();
  watchdog.set_step("webview_close");
  std::this_thread::sleep_for(50ms);
  EXPECT_FALSE(fired.load(std::memory_order_acquire));
  watchdog.finish();
  EXPECT_FALSE(watchdog.fired());
}

TEST(TeardownWatchdog, FinishIsIdempotentAndDestructorJoins) {
  std::atomic<bool> fired{false};
  {
    teardown_watchdog watchdog(5s, [&](const char*) {
      fired.store(true, std::memory_order_release);
    });
    watchdog.start();
    watchdog.finish();
    watchdog.finish();  // second call: no-op, no hang
  }  // destructor: joins (already joined), must not hang or fire
  EXPECT_FALSE(fired.load(std::memory_order_acquire));
}

TEST(TeardownWatchdog, NeverFiresAfterFinishReturns) {
  // Race regression (PR #29 review): finish() completing teardown in
  // the same instant the deadline expires must not fire the action.
  // Invariant across many tight iterations: the action never STARTS
  // after finish() has returned.
  for (int iteration = 0; iteration < 200; ++iteration) {
    std::atomic<bool> finish_returned{false};
    std::atomic<bool> fired_after_finish{false};
    teardown_watchdog watchdog(1ms, [&](const char*) {
      if (finish_returned.load(std::memory_order_acquire)) {
        fired_after_finish.store(true, std::memory_order_release);
      }
    });
    watchdog.start();
    watchdog.set_step("webview_close");
    watchdog.finish();
    finish_returned.store(true, std::memory_order_release);
    EXPECT_FALSE(fired_after_finish.load(std::memory_order_acquire))
        << "iteration " << iteration;
  }
}

TEST(TeardownWatchdog, StartReportsArmedAndZeroDeadlineIsNotAFailure) {
  teardown_watchdog armed(5000ms, [](const char*) {});
  EXPECT_TRUE(armed.start());
  EXPECT_FALSE(armed.arm_failed());
  // A second start() while armed is a no-op that still reports armed.
  EXPECT_TRUE(armed.start());
  armed.finish();
  EXPECT_FALSE(armed.fired());

  teardown_watchdog disabled(0ms, [](const char*) {});
  EXPECT_FALSE(disabled.start());
  EXPECT_FALSE(disabled.arm_failed());
  disabled.finish();
}

TEST(RunBounded, ReturnsFalseWhenWorkBlocksPastDeadline) {
  const auto start = std::chrono::steady_clock::now();
  const bool completed = qcore::host::detail::run_bounded(
      [] { std::this_thread::sleep_for(10s); }, 100ms);
  const auto elapsed = std::chrono::steady_clock::now() - start;
  EXPECT_FALSE(completed);
  // Bounded: returns near the deadline, not after the 10s of work.
  EXPECT_LT(elapsed, 2s);
}

TEST(RunBounded, ReturnsTrueWhenWorkCompletesInTime) {
  std::atomic<bool> ran{false};
  const bool completed = qcore::host::detail::run_bounded(
      [&ran] { ran.store(true, std::memory_order_release); }, 5s);
  EXPECT_TRUE(completed);
  EXPECT_TRUE(ran.load(std::memory_order_acquire));
}

TEST(RunBounded, ReturnsFalseWhenWorkThrows) {
  const bool completed = qcore::host::detail::run_bounded(
      [] { throw std::runtime_error("bounded helper failure"); }, 5s);
  EXPECT_FALSE(completed);
}

}  // namespace
