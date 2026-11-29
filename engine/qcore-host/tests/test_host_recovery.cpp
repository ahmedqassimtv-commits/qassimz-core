// GTest suite for qcore::host::recovery — the recovery state machine
// (Phase 03, Step 2). Pins the §5.6 / §6.4 rules: renderer/frame failures
// reload on the 1st and 2nd failure inside the window, show the fallback
// on the 3rd; browser failure shuts down; gpu/utility/unknown do nothing;
// failures outside the window do not accumulate.
#include "gtest/gtest.h"

#include <chrono>
#include <cstdint>

#include "qcore/host/recovery.hpp"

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

  void AdvanceSeconds(std::int64_t seconds) {
    now += std::chrono::seconds(seconds);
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

TEST(RecoveryRenderer, OnRecoveredFromFailedReturnsToHealthyAndClears) {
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
  EXPECT_EQ(rec.failure_count(), 0u);
  EXPECT_EQ(rec.recovery_count(), 1u);
  // A fresh failure after recovery reloads again, not the fallback.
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

}  // namespace
