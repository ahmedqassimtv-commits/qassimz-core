// qcore::host::lifecycle — lifecycle state machine (Phase 3, Step 2).
//
// Pure logic, headless-testable. No Windows types, no threads: the host
// runs on a single UI thread (§2.2 of the plan), so no locking is needed.
//
// The transition table (§5.2) is a FROZEN contract — the only legal moves:
//   created      -> starting
//   starting     -> running | failed
//   running      -> shutting_down
//   shutting_down -> stopped | failed
//   failed       -> stopped
// Every other move returns err() (qcore::errors::kInvalidArgument,
// category "host.lifecycle"). `failed` is terminal except to `stopped`.
#pragma once

#include <cstdint>
#include <string_view>

#include "qcore/error.hpp"
#include "qcore/result.hpp"

namespace qcore::host {

// Fixed uint8_t base (performance-enum-size): the six states fit in one
// byte; the default `int` base would waste three bytes per stored state.
enum class lifecycle_state : std::uint8_t {
  created,
  starting,
  running,
  shutting_down,
  stopped,
  failed
};

inline constexpr std::string_view lifecycle_state_name(
    lifecycle_state state) noexcept {
  switch (state) {
    case lifecycle_state::created:
      return "created";
    case lifecycle_state::starting:
      return "starting";
    case lifecycle_state::running:
      return "running";
    case lifecycle_state::shutting_down:
      return "shutting_down";
    case lifecycle_state::stopped:
      return "stopped";
    case lifecycle_state::failed:
      return "failed";
  }
  return "unknown";
}

class lifecycle {
 public:
  lifecycle() = default;

  lifecycle_state state() const { return state_; }

  // Moves to `next` when the transition table allows it; otherwise returns
  // err() and the state is unchanged.
  qcore::result<void> transition(lifecycle_state next);

 private:
  lifecycle_state state_ = lifecycle_state::created;
};

}  // namespace qcore::host
