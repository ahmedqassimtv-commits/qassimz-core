// GTest suite for qcore::host::diagnostics — the diagnostics snapshot
// (Phase 03, Step 2). Pins sample_diagnostics() against a real memory
// sample and a recovery machine with a known failure history.
#include "gtest/gtest.h"

#include <chrono>
#include <cstdint>

#include "qcore/host/diagnostics.hpp"
#include "qcore/host/recovery.hpp"

namespace {

using qcore::host::process_failure_kind;
using qcore::host::recovery;
using qcore::host::recovery_options;

// A recovery driven by a fake clock, as in test_host_recovery.cpp.
struct ClockFixture {
  std::chrono::steady_clock::time_point now =
      std::chrono::steady_clock::now();

  recovery MakeRecovery() {
    recovery_options options;
    options.clock = [this] { return now; };
    return recovery(options);
  }
};

TEST(DiagnosticsSnapshot, FreshRecoveryHasSaneMemoryAndZeroCounts) {
  const recovery rec;
  const auto snapshot = qcore::host::sample_diagnostics(rec);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_GT(snapshot.value().memory.working_set_bytes, 0ULL);
  EXPECT_GT(snapshot.value().memory.private_bytes, 0ULL);
  EXPECT_GE(snapshot.value().memory.peak_working_set_bytes,
            snapshot.value().memory.working_set_bytes);
  EXPECT_GE(snapshot.value().uptime_ms, 0ULL);
  EXPECT_EQ(snapshot.value().renderer_crashes, 0u);
  EXPECT_EQ(snapshot.value().recoveries, 0u);
  EXPECT_EQ(snapshot.value().other_process_failures, 0u);
}

TEST(DiagnosticsSnapshot, TwoRendererFailuresCountAsTwoCrashes) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            qcore::host::recovery_action::reload);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            qcore::host::recovery_action::reload);

  const auto snapshot = qcore::host::sample_diagnostics(rec);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot.value().renderer_crashes, 2u);
  EXPECT_EQ(snapshot.value().recoveries, 0u);
  EXPECT_GT(snapshot.value().memory.working_set_bytes, 0ULL);
  EXPECT_GE(snapshot.value().memory.peak_working_set_bytes,
            snapshot.value().memory.working_set_bytes);
}

TEST(DiagnosticsSnapshot, OnRecoveredCountsOneRecoveryAndKeepsCrashes) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            qcore::host::recovery_action::reload);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::renderer),
            qcore::host::recovery_action::reload);
  rec.on_recovered();

  const auto snapshot = qcore::host::sample_diagnostics(rec);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot.value().renderer_crashes, 2u);
  EXPECT_EQ(snapshot.value().recoveries, 1u);
}

TEST(DiagnosticsSnapshot, BrowserFailureDoesNotCountAsRendererCrash) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::browser),
            qcore::host::recovery_action::shutdown);

  const auto snapshot = qcore::host::sample_diagnostics(rec);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot.value().renderer_crashes, 0u);
  EXPECT_EQ(snapshot.value().recoveries, 0u);
}

// --- other_process_failures (Step 3) ---------------------------------------
// gpu/utility/unknown failures surface here and nowhere else in the
// snapshot; the count survives a later recovery.

TEST(DiagnosticsSnapshot, GpuAndUtilityFailuresCountAsOtherProcessFailures) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::gpu),
            qcore::host::recovery_action::none);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::utility),
            qcore::host::recovery_action::none);
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::unknown),
            qcore::host::recovery_action::none);

  const auto snapshot = qcore::host::sample_diagnostics(rec);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot.value().other_process_failures, 3u);
  EXPECT_EQ(snapshot.value().renderer_crashes, 0u);
  EXPECT_EQ(snapshot.value().recoveries, 0u);
}

TEST(DiagnosticsSnapshot, OtherProcessFailuresSurviveRecovery) {
  ClockFixture fixture;
  recovery rec = fixture.MakeRecovery();
  EXPECT_EQ(rec.on_process_failed(process_failure_kind::gpu),
            qcore::host::recovery_action::none);
  rec.on_recovered();

  const auto snapshot = qcore::host::sample_diagnostics(rec);
  ASSERT_TRUE(snapshot.has_value());
  EXPECT_EQ(snapshot.value().other_process_failures, 1u);
  EXPECT_EQ(snapshot.value().recoveries, 1u);
  EXPECT_EQ(snapshot.value().renderer_crashes, 0u);
}

TEST(DiagnosticsSnapshot, UptimeDoesNotGoBackwards) {
  const recovery rec;
  const auto first = qcore::host::sample_diagnostics(rec);
  const auto second = qcore::host::sample_diagnostics(rec);
  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  EXPECT_GE(second.value().uptime_ms, first.value().uptime_ms);
}

}  // namespace
