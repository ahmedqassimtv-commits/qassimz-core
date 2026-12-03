// GTest suite for qcore::host::recovery — the recovery state machine
// (Phase 03, Step 2). Pins the §5.6 / §6.4 rules: renderer/frame failures
// reload on the 1st and 2nd failure inside the window, show the fallback
// on the 3rd; browser failure shuts down; gpu/utility/unknown do nothing;
// failures outside the window do not accumulate.
#include "gtest/gtest.h"

#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string>

#include "qcore/error.hpp"
#include "qcore/host/recovery.hpp"
#include "qcore/logging.hpp"

namespace {

using qcore::host::process_failure_kind;
using qcore::host::recovery;
using qcore::host::recovery_action;
using qcore::host::recovery_options;
using qcore::host::recovery_state;

// A recovery driven by a fake clock: the test advances `now` and every
// window/pruning decision follows it deterministically.
struct ClockFixture {
  std::chrono::steady_clock::time_point now =
      std::chrono::steady_clock::now();

  recovery MakeRecovery() {
    recovery_options options;
    options.clock = [this] { return now; };
    return recovery(options);
  }

  recovery MakeRecoveryWithStability(std::int32_t stability_seconds) {
    recovery_options options;
    options.stability_seconds = stability_seconds;
    options.clock = [this] { return now; };
    return recovery(options);
  }

  void AdvanceSeconds(std::int64_t seconds) {
    now += std::chrono::seconds(seconds);
  }

  void AdvanceMilliseconds(std::int64_t milliseconds) {
    now += std::chrono::milliseconds(milliseconds);
  }
};

TEST(RecoveryInitial, StartsHealthyWithZeroCounts) {
  const recovery rec;
  EXPECT_EQ(rec.state(), recovery_state::healthy);
  EXPECT_EQ(rec.failure_count(), 0u);
  EXPECT_EQ(rec.total_failures(), 0u);
  EXPECT_EQ(rec.recovery_count(), 0u);
  EXPECT_EQ(rec.other_failures(), 0u);
}

TEST(RecoveryRenderer, FirstFailureReloadsAndEntersRecovering) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.state(), recovery_state::recovering);
  EXPECT_EQ(rec.failure_count(), 1u);
  EXPECT_EQ(rec.total_failures(), 1u);
}

TEST(RecoveryRenderer, SecondFailureWithinWindowReloadsAgain) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.state(), recovery_state::recovering);
  EXPECT_EQ(rec.failure_count(), 2u);
  EXPECT_EQ(rec.total_failures(), 2u);
}

TEST(RecoveryRenderer, ThirdFailureWithinWindowShowsFallbackAndFails) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::show_fallback);
  EXPECT_EQ(rec.state(), recovery_state::failed);
  EXPECT_EQ(rec.failure_count(), 3u);
  EXPECT_EQ(rec.total_failures(), 3u);
}

TEST(RecoveryRenderer, FourthFailureWhileFailedShowsFallbackAgain) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::show_fallback);
  EXPECT_EQ(rec.state(), recovery_state::failed);
  // Failed is sticky for renderer failures until on_recovered().
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::show_fallback);
  EXPECT_EQ(rec.state(), recovery_state::failed);
  EXPECT_EQ(rec.total_failures(), 4u);
}

TEST(RecoveryRenderer, OnRecoveredFromFailedReturnsToHealthyAndClearsAfterStability) {
  // Expectation updated (v0.2.1 stability gate): on_recovered() no
  // longer clears the window immediately — the 3 failures stay
  // pending until the renderer has been healthy for
  // stability_seconds (30), then the lazy clear applies.
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::show_fallback);
  EXPECT_EQ(rec.state(), recovery_state::failed);
  rec.on_recovered();
  EXPECT_EQ(rec.state(), recovery_state::healthy);
  EXPECT_EQ(rec.recovery_count(), 1u);
  // Still inside the stability period: the window has not cleared.
  EXPECT_EQ(rec.failure_count(), 3u);
  fixture.AdvanceSeconds(30);
  EXPECT_EQ(rec.failure_count(), 0u);
  // A fresh failure after the stability clear reloads again, not the
  // fallback.
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.state(), recovery_state::recovering);
}

TEST(RecoveryWindow, FailuresSpacedSixtyOneSecondsApartNeverFallback) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  for (int i = 0; i < 3; ++i) {
    EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
              recovery_action::reload)
        << "failure " << i;
    EXPECT_EQ(rec.state(), recovery_state::recovering);
    EXPECT_EQ(rec.failure_count(), 1u)
        << "older failures must have been pruned";
    fixture.AdvanceSeconds(61);
  }
  EXPECT_NE(rec.state(), recovery_state::failed);
  EXPECT_EQ(rec.total_failures(), 3u);
}

TEST(RecoveryWindow, OldFailuresArePrunedBeforeCountingTheNext) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.failure_count(), 2u);
  fixture.AdvanceSeconds(61);
  // Both earlier failures are outside the 60 s window now, so this is
  // counted as the first failure in the window — a reload, not fallback.
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.failure_count(), 1u);
  EXPECT_EQ(rec.state(), recovery_state::recovering);
}

TEST(RecoveryWindow, FailuresJustInsideTheWindowStillAccumulate) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  fixture.AdvanceSeconds(59);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  // Still 59 s after the first failure, so all three are inside the
  // 60 s window and the third failure exhausts the budget. (The exact
  // behaviour at precisely 60 s is an implementation detail and is not
  // pinned here.)
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::show_fallback);
  EXPECT_EQ(rec.state(), recovery_state::failed);
}

TEST(RecoveryKinds, BrowserFailureShutsDownAndFails) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::browser),
            recovery_action::shutdown);
  EXPECT_EQ(rec.state(), recovery_state::failed);
}

TEST(RecoveryKinds, BrowserFailureDoesNotCountAsRendererCrash) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::browser),
            recovery_action::shutdown);
  EXPECT_EQ(rec.total_failures(), 0u);
  EXPECT_EQ(rec.failure_count(), 0u);
}

TEST(RecoveryKinds, GpuFailureFromHealthyIsNoneAndDegraded) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::gpu),
            recovery_action::none);
  EXPECT_EQ(rec.state(), recovery_state::degraded);
  EXPECT_EQ(rec.total_failures(), 0u);
  EXPECT_EQ(rec.failure_count(), 0u);
}

TEST(RecoveryKinds, UtilityFailureIsNone) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::utility),
            recovery_action::none);
  EXPECT_EQ(rec.state(), recovery_state::degraded);
  EXPECT_EQ(rec.total_failures(), 0u);
}

TEST(RecoveryKinds, UnknownFailureIsNone) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::unknown),
            recovery_action::none);
  EXPECT_EQ(rec.state(), recovery_state::degraded);
}

TEST(RecoveryKinds, FrameFailureBehavesLikeRenderer) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::frame),
            recovery_action::reload);
  EXPECT_EQ(rec.state(), recovery_state::recovering);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::frame),
            recovery_action::reload);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::frame),
            recovery_action::show_fallback);
  EXPECT_EQ(rec.state(), recovery_state::failed);
  EXPECT_EQ(rec.total_failures(), 3u);
}

TEST(RecoveryKinds, MixedRendererAndFrameFailuresShareOneBudget) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::frame),
            recovery_action::reload);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::show_fallback);
  EXPECT_EQ(rec.total_failures(), 3u);
}

TEST(RecoveryKinds, TotalFailuresCountsRendererAndFrameOnly) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::frame),
            recovery_action::reload);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::browser),
            recovery_action::shutdown);
  EXPECT_EQ(rec.total_failures(), 2u);
}

TEST(RecoveryReset, OnRecoveredWhenHealthyIsANoop) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  rec.on_recovered();
  EXPECT_EQ(rec.state(), recovery_state::healthy);
  EXPECT_EQ(rec.recovery_count(), 0u);
  EXPECT_EQ(rec.failure_count(), 0u);
}

TEST(RecoveryReset, OnRecoveredAfterReloadCountsOneRecovery) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  rec.on_recovered();
  EXPECT_EQ(rec.state(), recovery_state::healthy);
  EXPECT_EQ(rec.recovery_count(), 1u);
  // Expectation updated (v0.2.1 stability gate): the failure stays in
  // the window until the 30 s stability period elapses, then the
  // lazy clear empties it.
  EXPECT_EQ(rec.failure_count(), 1u);
  fixture.AdvanceSeconds(30);
  EXPECT_EQ(rec.failure_count(), 0u);
  EXPECT_EQ(rec.total_failures(), 1u);
}

TEST(RecoveryState, StateNamesAreStable) {
  EXPECT_EQ(qcore::host::recovery_state_name(recovery_state::healthy),
            "healthy");
  EXPECT_EQ(qcore::host::recovery_state_name(recovery_state::degraded),
            "degraded");
  EXPECT_EQ(qcore::host::recovery_state_name(recovery_state::recovering),
            "recovering");
  EXPECT_EQ(qcore::host::recovery_state_name(recovery_state::failed),
            "failed");
  EXPECT_EQ(qcore::host::recovery_action_name(recovery_action::none), "none");
  EXPECT_EQ(qcore::host::recovery_action_name(recovery_action::reload),
            "reload");
  EXPECT_EQ(
      qcore::host::recovery_action_name(recovery_action::show_fallback),
      "show_fallback");
  EXPECT_EQ(qcore::host::recovery_action_name(recovery_action::shutdown),
            "shutdown");
}

// --- other_failures() counter (Step 3) -------------------------------------
// gpu/utility/unknown failures count here and NOWHERE else: they do not
// touch total_failures() or the windowed failure_count(), and
// on_recovered() does not reset them.

TEST(RecoveryOtherFailures, GpuFailureCountsAndDoesNotTouchTotal) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::gpu),
            recovery_action::none);
  EXPECT_EQ(rec.other_failures(), 1u);
  EXPECT_EQ(rec.total_failures(), 0u);
  EXPECT_EQ(rec.failure_count(), 0u);
}

TEST(RecoveryOtherFailures, UtilityFailureCounts) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::utility),
            recovery_action::none);
  EXPECT_EQ(rec.other_failures(), 1u);
  EXPECT_EQ(rec.total_failures(), 0u);
}

TEST(RecoveryOtherFailures, UnknownFailureCounts) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::unknown),
            recovery_action::none);
  EXPECT_EQ(rec.other_failures(), 1u);
  EXPECT_EQ(rec.total_failures(), 0u);
}

TEST(RecoveryOtherFailures, FailuresAccumulateAcrossKinds) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::gpu),
            recovery_action::none);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::utility),
            recovery_action::none);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::unknown),
            recovery_action::none);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::gpu),
            recovery_action::none);
  EXPECT_EQ(rec.other_failures(), 4u);
  EXPECT_EQ(rec.total_failures(), 0u);
  EXPECT_EQ(rec.failure_count(), 0u);
}

TEST(RecoveryOtherFailures, OnRecoveredDoesNotResetOtherFailures) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::gpu),
            recovery_action::none);
  EXPECT_EQ(rec.other_failures(), 1u);
  rec.on_recovered();
  EXPECT_EQ(rec.state(), recovery_state::healthy);
  EXPECT_EQ(rec.recovery_count(), 1u);
  // The count survives recovery: it is a lifetime total, not windowed.
  EXPECT_EQ(rec.other_failures(), 1u);
}

TEST(RecoveryOtherFailures, RendererAndBrowserFailuresDoNotCount) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::frame),
            recovery_action::reload);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::browser),
            recovery_action::shutdown);
  EXPECT_EQ(rec.other_failures(), 0u);
  EXPECT_EQ(rec.total_failures(), 2u);
}

// ---------------------------------------------------------------------------
// Stability gate (v0.2.1): the failure window clears only after the
// renderer stays healthy for stability_seconds (default 30). Clearing
// is lazy — applied at the first on_process_failed()/failure_count()
// at or after the deadline; no timers run.
// ---------------------------------------------------------------------------

TEST(RecoveryStability, FlappingExhaustsBudget) {
  // The pre-v0.2.1 defeat: fail -> recover -> fail cleared the window
  // on every recovery, so this sequence never reached the fallback.
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  rec.on_recovered();
  fixture.AdvanceSeconds(5);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  rec.on_recovered();
  fixture.AdvanceSeconds(5);
  // Third failure inside the stability period: budget exhausted.
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::show_fallback);
  EXPECT_EQ(rec.state(), recovery_state::failed);
  EXPECT_EQ(rec.failure_count(), 3u);
  EXPECT_EQ(rec.total_failures(), 3u);
}

TEST(RecoveryStability, StabilityExpiryClearsWindow) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  rec.on_recovered();
  fixture.AdvanceSeconds(31);
  // Past the stability deadline: the lazy clear has emptied the
  // window, so the next failure starts a fresh budget.
  EXPECT_EQ(rec.failure_count(), 0u);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.failure_count(), 1u);
}

TEST(RecoveryStability, ExactThirtySecondsClears) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  rec.on_recovered();
  fixture.AdvanceSeconds(30);
  // At the deadline exactly (>=): cleared.
  EXPECT_EQ(rec.failure_count(), 0u);
}

TEST(RecoveryStability, JustBeforeThirtySecondsKeepsWindow) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  rec.on_recovered();
  fixture.AdvanceMilliseconds(29999);
  // 29.999 s healthy: not yet stable, the failure still counts.
  EXPECT_EQ(rec.failure_count(), 1u);
  // And a failure here joins the same window (2nd failure).
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.failure_count(), 2u);
}

TEST(RecoveryStability, BackwardClockDoesNotClearEarly) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  rec.on_recovered();
  // Clock moves backwards (defensive case; production clocks are
  // monotonic): elapsed time is negative, nothing clears.
  fixture.AdvanceSeconds(-10);
  EXPECT_EQ(rec.failure_count(), 1u);
  // Returning to the recovery instant still does not clear; only
  // reaching the deadline does.
  fixture.AdvanceSeconds(10);
  EXPECT_EQ(rec.failure_count(), 1u);
  fixture.AdvanceSeconds(30);
  EXPECT_EQ(rec.failure_count(), 0u);
}

TEST(RecoveryStability, ZeroStabilityClearsImmediately) {
  // stability_seconds == 0 is the documented legacy behaviour:
  // on_recovered() clears the window at once.
  ClockFixture fixture;
  recovery rec = fixture.MakeRecoveryWithStability(0);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  rec.on_recovered();
  EXPECT_EQ(rec.failure_count(), 0u);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  EXPECT_EQ(rec.failure_count(), 1u);
}

TEST(RecoveryStability, NegativeStabilityIsRejected) {
  recovery_options options;
  options.stability_seconds = -1;
  const auto valid = qcore::host::validate_recovery_options(options);
  ASSERT_FALSE(valid.has_value());
  EXPECT_EQ(valid.error().code, qcore::errors::kInvalidArgument);
  // HOST-10: the constructor never throws; create() returns the
  // kInvalidArgument error instead.
  EXPECT_NO_THROW(recovery{options});
  const auto created = recovery::create(options);
  ASSERT_FALSE(created.has_value());
  EXPECT_EQ(created.error().code, qcore::errors::kInvalidArgument);
  // The boundary values are accepted.
  options.stability_seconds = 0;
  EXPECT_TRUE(qcore::host::validate_recovery_options(options).has_value());
  options.stability_seconds = 30;
  EXPECT_TRUE(qcore::host::validate_recovery_options(options).has_value());
}

// HOST-06: zero budget/window are misconfigurations, rejected.
TEST(RecoveryOptions, ZeroBudgetAndWindowRejected) {
  recovery_options options;
  options.max_failures = 0;
  EXPECT_FALSE(qcore::host::validate_recovery_options(options).has_value());
  EXPECT_FALSE(recovery::create(options).has_value());
  options = recovery_options{};
  options.window_seconds = 0;
  EXPECT_FALSE(qcore::host::validate_recovery_options(options).has_value());
  options = recovery_options{};
  EXPECT_TRUE(recovery::create(options).has_value());
}

TEST(RecoveryStability, StaleRecoveryDoesNotClearAfterNewFailure) {
  // Review finding: a pending stability clear must not survive a new
  // failure. fail -> recover -> fail at +10 s (the reload itself
  // failed, no second on_recovered): at +30 s from the FIRST
  // recovery the window must NOT clear — the renderer was never
  // healthy for 30 s.
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  rec.on_recovered();
  fixture.AdvanceSeconds(10);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  fixture.AdvanceSeconds(25);
  // 35 s since the first recovery, but the pending clear was
  // cancelled by the second failure.
  EXPECT_EQ(rec.failure_count(), 2u);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::show_fallback);
  EXPECT_EQ(rec.state(), recovery_state::failed);
}

TEST(RecoveryStability, StaleRecoveryDoesNotClearAfterNewFrameFailure) {
  // Same stale-recovery scenario through the frame kind.
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::frame),
            recovery_action::reload);
  rec.on_recovered();
  fixture.AdvanceSeconds(10);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::frame),
            recovery_action::reload);
  fixture.AdvanceSeconds(25);
  EXPECT_EQ(rec.failure_count(), 2u);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::frame),
            recovery_action::show_fallback);
}

TEST(RecoveryStability, StabilityCountsFromSecondRecovery) {
  // After a new failure cancels the pending clear, the next
  // on_recovered() starts the stability period from itself, not
  // from the first recovery.
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  rec.on_recovered();
  fixture.AdvanceSeconds(10);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  rec.on_recovered();
  // 30 s after the FIRST recovery, 20 s after the second: the
  // window must still hold both failures.
  fixture.AdvanceSeconds(20);
  EXPECT_EQ(rec.failure_count(), 2u);
  // 30 s after the SECOND recovery: cleared.
  fixture.AdvanceSeconds(10);
  EXPECT_EQ(rec.failure_count(), 0u);
}

TEST(RecoveryStability, TransitionsLogBudgetCounts) {
  qcore::logging::logger_options logger_opts;
  logger_opts.console_sink = false;
  logger_opts.debugger_sink = false;
  qcore::logging::logger logger(logger_opts);
  ClockFixture fixture;
  recovery_options options;
  options.clock = [&fixture] { return fixture.now; };
  options.logger = &logger;
  recovery rec(options);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            recovery_action::reload);
  rec.on_recovered();
  fixture.AdvanceSeconds(30);
  EXPECT_EQ(rec.failure_count(), 0u);
  const std::vector<qcore::logging::record> records =
      logger.recent_breadcrumbs(16);
  bool saw_failure = false;
  bool saw_recovered = false;
  bool saw_clear = false;
  for (const qcore::logging::record& entry : records) {
    if (entry.message == "renderer failure recorded") {
      saw_failure = true;
      bool has_window_count = false;
      for (const qcore::logging::field& field : entry.fields) {
        if (field.key == "failures_in_window" && field.value == "1") {
          has_window_count = true;
        }
      }
      EXPECT_TRUE(has_window_count);
    }
    if (entry.message == "renderer recovered (stability pending)") {
      saw_recovered = true;
    }
    if (entry.message == "stability window cleared") {
      saw_clear = true;
    }
  }
  EXPECT_TRUE(saw_failure);
  EXPECT_TRUE(saw_recovered);
  EXPECT_TRUE(saw_clear);
}

}  // namespace
