// qcore::host::lifecycle — lifecycle state machine (Phase 3, Step 2).
//
// Pure logic, headless-testable. The transition table (§5.2 of the plan)
// is a FROZEN contract — the only legal moves:
//   created       -> starting | degraded
//   starting      -> running | degraded | failed
//   running       -> shutting_down
//   degraded      -> shutting_down
//   shutting_down -> stopped | failed
//   failed        -> stopped
//
// `degraded` is the startup-failure state: the web layer never came up, the
// host is still alive and its loop still runs. A failure can arrive before
// run() (state `created`) or during startup (state `starting`), so both move
// to it, and it shuts down like any live host.
// Every other move returns err() (qcore::errors::kInvalidArgument,
// category "host.lifecycle") and leaves the state unchanged.

#include "qcore/host/lifecycle.hpp"

#include <string>

namespace qcore::host {

qcore::result<void> lifecycle::transition(lifecycle_state next) {
  const lifecycle_state current = state();
  bool legal = false;
  switch (current) {
    case lifecycle_state::created:
      legal = (next == lifecycle_state::starting ||
               next == lifecycle_state::degraded);
      break;
    case lifecycle_state::starting:
      legal = (next == lifecycle_state::running ||
               next == lifecycle_state::degraded ||
               next == lifecycle_state::failed);
      break;
    case lifecycle_state::running:
    case lifecycle_state::degraded:
      // Both are live hosts: shutting down is the only way out, and the
      // teardown is the same one.
      legal = (next == lifecycle_state::shutting_down);
      break;
    case lifecycle_state::shutting_down:
      legal = (next == lifecycle_state::stopped ||
               next == lifecycle_state::failed);
      break;
    case lifecycle_state::stopped:
      legal = false;
      break;
    case lifecycle_state::failed:
      legal = (next == lifecycle_state::stopped);
      break;
  }

  if (!legal) {
    return qcore::result<void>::err(qcore::error{
        qcore::errors::kInvalidArgument,
        std::string("illegal lifecycle transition from '") +
            std::string(lifecycle_state_name(current)) + "' to '" +
            std::string(lifecycle_state_name(next)) + "'",
        "host.lifecycle"});
  }

  state_.store(next, std::memory_order_release);
  return qcore::result<void>::ok();
}

}  // namespace qcore::host
