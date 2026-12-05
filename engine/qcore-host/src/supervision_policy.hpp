// qcore::host::detail::supervision_policy — the pure worker-restart
// policy (Phase 06 Step 2).
//
// Pure C++20, no platform or IPC types: the restart arithmetic lives
// here so it is unit-testable without a process, a pipe, or a clock.
// worker_supervisor.cpp owns the effects (launch, backoff waits,
// state publication); this header only answers three questions:
//
//   * how long to wait before the next restart,
//   * whether the restart budget is exhausted (crash-loop stop),
//   * whether a connection lived long enough to reset the budget.
//
// Failure counting: `consecutive_failures` counts failed launches /
// connections in a row. A connection that stayed up at least
// `stability_period` resets the count before its own failure is
// added (so a stable connection that later dies is failure 1, not
// failure N+1). The budget is exhausted when the count EXCEEDS
// max_restarts: with max_restarts = 5 the supervisor performs 5
// restarts (6 launches total) and the 6th consecutive failure moves
// it to the terminal failed state.
#pragma once

#include <chrono>
#include <cstdint>

namespace qcore::host::detail {

struct supervision_policy {
  // Restarts allowed after consecutive failures before the
  // supervisor gives up (terminal failed state). 0 = no restarts:
  // the first failure is terminal.
  std::uint32_t max_restarts = 5;
  // Backoff for the first restart; doubles per consecutive failure.
  std::chrono::milliseconds base_delay{250};
  // Backoff cap.
  std::chrono::milliseconds max_delay{5000};
  // A connection that survives this long resets the failure count.
  std::chrono::milliseconds stability_period{10000};
};

// Delay before the restart that follows the Nth consecutive failure
// (N >= 1): base_delay * 2^(N-1), capped at max_delay. Saturating:
// safe for any failure count, never overflows.
inline std::chrono::milliseconds restart_delay(
    const supervision_policy& policy,
    std::uint32_t consecutive_failures) noexcept {
  if (consecutive_failures == 0) {
    return std::chrono::milliseconds{0};
  }
  std::chrono::milliseconds delay = policy.base_delay;
  for (std::uint32_t i = 1; i < consecutive_failures; ++i) {
    if (delay >= policy.max_delay) {
      return policy.max_delay;
    }
    delay *= 2;
  }
  return delay > policy.max_delay ? policy.max_delay : delay;
}

// True when the restart budget is spent: more consecutive failures
// than restarts allowed. The supervisor stops (terminal failed)
// instead of spinning in a crash loop.
inline bool restart_budget_exhausted(
    const supervision_policy& policy,
    std::uint32_t consecutive_failures) noexcept {
  return consecutive_failures > policy.max_restarts;
}

// True when a connection that stayed connected for `connected_for`
// earned a budget reset.
inline bool connection_was_stable(
    const supervision_policy& policy,
    std::chrono::milliseconds connected_for) noexcept {
  return connected_for >= policy.stability_period;
}

// The failure count after one more failure. A connection that was
// stable resets the budget first, so its failure counts as 1; any
// other failure increments the count. Takes the connected duration
// (not a bare bool) so the stability decision stays in one place
// and the parameters cannot be swapped by mistake.
inline std::uint32_t next_failure_count(
    const supervision_policy& policy, std::uint32_t previous_failures,
    std::chrono::milliseconds connected_for) noexcept {
  return connection_was_stable(policy, connected_for)
             ? 1U
             : previous_failures + 1U;
}

}  // namespace qcore::host::detail
