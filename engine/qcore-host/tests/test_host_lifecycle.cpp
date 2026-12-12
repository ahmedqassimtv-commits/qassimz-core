// GTest suite for qcore::host::lifecycle — the lifecycle state machine
// (Phase 03, Step 2). Pins the frozen transition table (§5.2): the only
// legal moves are created->starting, starting->running|failed,
// running->shutting_down, shutting_down->stopped|failed, failed->stopped.
#include "gtest/gtest.h"

#include <array>

#include "qcore/host/lifecycle.hpp"

namespace {

using qcore::host::lifecycle;
using qcore::host::lifecycle_state;

constexpr std::array<lifecycle_state, 7> kAllStates = {
    lifecycle_state::created,  lifecycle_state::starting,
    lifecycle_state::running,  lifecycle_state::degraded,
    lifecycle_state::shutting_down, lifecycle_state::stopped,
    lifecycle_state::failed,
};

// One transition, bundled so the two states cannot be swapped at the call
// site (bugprone-easily-swappable-parameters).
struct transition_probe {
  lifecycle_state from;
  lifecycle_state to;
};

// The frozen transition table. Must match lifecycle.hpp exactly.
bool IsLegal(transition_probe probe) {
  switch (probe.from) {
    case lifecycle_state::created:
      return probe.to == lifecycle_state::starting ||
             probe.to == lifecycle_state::degraded;
    case lifecycle_state::starting:
      return probe.to == lifecycle_state::running ||
             probe.to == lifecycle_state::degraded ||
             probe.to == lifecycle_state::failed;
    case lifecycle_state::running:
      return probe.to == lifecycle_state::shutting_down;
    case lifecycle_state::degraded:
      return probe.to == lifecycle_state::shutting_down;
    case lifecycle_state::shutting_down:
      return probe.to == lifecycle_state::stopped ||
             probe.to == lifecycle_state::failed;
    case lifecycle_state::stopped:
      return false;
    case lifecycle_state::failed:
      return probe.to == lifecycle_state::stopped;
  }
  return false;
}

// Builds a lifecycle already sitting in `target`, driven there through
// legal transitions only. Each step is expected to succeed.
lifecycle LifecycleInState(lifecycle_state target) {
  lifecycle machine;
  switch (target) {
    case lifecycle_state::created:
      break;
    case lifecycle_state::starting:
      EXPECT_TRUE(machine.transition(lifecycle_state::starting).has_value());
      break;
    case lifecycle_state::running:
      EXPECT_TRUE(machine.transition(lifecycle_state::starting).has_value());
      EXPECT_TRUE(machine.transition(lifecycle_state::running).has_value());
      break;
    case lifecycle_state::degraded:
      EXPECT_TRUE(machine.transition(lifecycle_state::starting).has_value());
      EXPECT_TRUE(machine.transition(lifecycle_state::degraded).has_value());
      break;
    case lifecycle_state::shutting_down:
      EXPECT_TRUE(machine.transition(lifecycle_state::starting).has_value());
      EXPECT_TRUE(machine.transition(lifecycle_state::running).has_value());
      EXPECT_TRUE(
          machine.transition(lifecycle_state::shutting_down).has_value());
      break;
    case lifecycle_state::stopped:
      EXPECT_TRUE(machine.transition(lifecycle_state::starting).has_value());
      EXPECT_TRUE(machine.transition(lifecycle_state::running).has_value());
      EXPECT_TRUE(
          machine.transition(lifecycle_state::shutting_down).has_value());
      EXPECT_TRUE(machine.transition(lifecycle_state::stopped).has_value());
      break;
    case lifecycle_state::failed:
      EXPECT_TRUE(machine.transition(lifecycle_state::starting).has_value());
      EXPECT_TRUE(machine.transition(lifecycle_state::failed).has_value());
      break;
  }
  EXPECT_EQ(machine.state(), target);
  return machine;
}

TEST(LifecycleState, StartsInCreated) {
  const lifecycle machine;
  EXPECT_EQ(machine.state(), lifecycle_state::created);
}

TEST(LifecycleState, StateNamesAreStable) {
  EXPECT_EQ(qcore::host::lifecycle_state_name(lifecycle_state::created),
            "created");
  EXPECT_EQ(qcore::host::lifecycle_state_name(lifecycle_state::starting),
            "starting");
  EXPECT_EQ(qcore::host::lifecycle_state_name(lifecycle_state::running),
            "running");
  EXPECT_EQ(
      qcore::host::lifecycle_state_name(lifecycle_state::shutting_down),
      "shutting_down");
  EXPECT_EQ(qcore::host::lifecycle_state_name(lifecycle_state::stopped),
            "stopped");
  EXPECT_EQ(qcore::host::lifecycle_state_name(lifecycle_state::failed),
            "failed");
}

TEST(LifecycleTransitions, FullLegalChainCreatedToStopped) {
  lifecycle machine;
  EXPECT_EQ(machine.state(), lifecycle_state::created);

  EXPECT_TRUE(machine.transition(lifecycle_state::starting).has_value());
  EXPECT_EQ(machine.state(), lifecycle_state::starting);

  EXPECT_TRUE(machine.transition(lifecycle_state::running).has_value());
  EXPECT_EQ(machine.state(), lifecycle_state::running);

  EXPECT_TRUE(
      machine.transition(lifecycle_state::shutting_down).has_value());
  EXPECT_EQ(machine.state(), lifecycle_state::shutting_down);

  EXPECT_TRUE(machine.transition(lifecycle_state::stopped).has_value());
  EXPECT_EQ(machine.state(), lifecycle_state::stopped);
}

TEST(LifecycleTransitions, StartingToFailedThenStoppedIsLegal) {
  lifecycle machine;
  EXPECT_TRUE(machine.transition(lifecycle_state::starting).has_value());
  EXPECT_TRUE(machine.transition(lifecycle_state::failed).has_value());
  EXPECT_EQ(machine.state(), lifecycle_state::failed);
  EXPECT_TRUE(machine.transition(lifecycle_state::stopped).has_value());
  EXPECT_EQ(machine.state(), lifecycle_state::stopped);
}

TEST(LifecycleTransitions, ShuttingDownToFailedIsLegal) {
  lifecycle machine = LifecycleInState(lifecycle_state::shutting_down);
  EXPECT_TRUE(machine.transition(lifecycle_state::failed).has_value());
  EXPECT_EQ(machine.state(), lifecycle_state::failed);
  EXPECT_TRUE(machine.transition(lifecycle_state::stopped).has_value());
  EXPECT_EQ(machine.state(), lifecycle_state::stopped);
}

TEST(LifecycleTransitions, EveryStateAgainstEveryTargetMatchesTheTable) {
  // Exhaustive: for every (from, to) pair, the transition succeeds exactly
  // when the frozen table allows it, and a failed transition leaves the
  // state unchanged.
  for (const lifecycle_state from : kAllStates) {
    for (const lifecycle_state to : kAllStates) {
      lifecycle machine = LifecycleInState(from);
      const auto result = machine.transition(to);
      if (IsLegal({from, to})) {
        EXPECT_TRUE(result.has_value())
            << "from " << qcore::host::lifecycle_state_name(from) << " to "
            << qcore::host::lifecycle_state_name(to)
            << " should be legal";
        EXPECT_EQ(machine.state(), to);
      } else {
        EXPECT_FALSE(result.has_value())
            << "from " << qcore::host::lifecycle_state_name(from) << " to "
            << qcore::host::lifecycle_state_name(to)
            << " should be illegal";
        EXPECT_EQ(machine.state(), from)
            << "failed transition changed the state";
      }
    }
  }
}

TEST(LifecycleTransitions, SameStateTransitionsAreIllegal) {
  for (const lifecycle_state state : kAllStates) {
    lifecycle machine = LifecycleInState(state);
    EXPECT_FALSE(machine.transition(state).has_value())
        << qcore::host::lifecycle_state_name(state) << " -> itself";
    EXPECT_EQ(machine.state(), state);
  }
}

TEST(LifecycleTransitions, StoppedIsTerminal) {
  lifecycle machine = LifecycleInState(lifecycle_state::stopped);
  for (const lifecycle_state to : kAllStates) {
    lifecycle attempt = LifecycleInState(lifecycle_state::stopped);
    EXPECT_FALSE(attempt.transition(to).has_value())
        << "stopped -> " << qcore::host::lifecycle_state_name(to);
    EXPECT_EQ(attempt.state(), lifecycle_state::stopped);
  }
  EXPECT_EQ(machine.state(), lifecycle_state::stopped);
}

TEST(LifecycleTransitions, FailedIsTerminalExceptToStopped) {
  for (const lifecycle_state to : kAllStates) {
    if (to == lifecycle_state::stopped) {
      continue;
    }
    lifecycle attempt = LifecycleInState(lifecycle_state::failed);
    EXPECT_FALSE(attempt.transition(to).has_value())
        << "failed -> " << qcore::host::lifecycle_state_name(to);
    EXPECT_EQ(attempt.state(), lifecycle_state::failed);
  }
}

TEST(LifecycleTransitions, FailedTransitionLeavesStateUnchanged) {
  lifecycle machine;
  EXPECT_FALSE(machine.transition(lifecycle_state::running).has_value());
  EXPECT_EQ(machine.state(), lifecycle_state::created);
  EXPECT_FALSE(machine.transition(lifecycle_state::stopped).has_value());
  EXPECT_EQ(machine.state(), lifecycle_state::created);
}

}  // namespace
