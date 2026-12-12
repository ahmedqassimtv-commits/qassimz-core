// qcore::host::lifecycle — lifecycle state machine (Phase 3, Step 2).
//
// Pure logic, headless-testable. No Windows types. Transitions happen
// on the single UI thread (§2.2 of the plan), but state() may be read
// from any thread (tests and diagnostics poll it while run() pumps on
// the UI thread), so the stored state is atomic: single-writer
// transitions, lock-free cross-thread reads, no data race.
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

#include <atomic>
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
  // The host is alive and its message loop runs, but the web layer could not
  // start. The editor is usable; the web surface is not. This is a state the
  // host stays in, not an exit: a slow or broken WebView2 must never be able
  // to stop the editor from opening.
  degraded,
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
    case lifecycle_state::degraded:
      return "degraded";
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
  // Movable (tests build a machine in a given state and move it out):
  // a move transfers the current state snapshot; the source keeps its
  // state. Copying is deleted — two machines must never alias one
  // state history.
  lifecycle(lifecycle&& other) noexcept
      : state_(other.state_.load(std::memory_order_acquire)) {}
  lifecycle& operator=(lifecycle&& other) noexcept {
    state_.store(other.state_.load(std::memory_order_acquire),
                 std::memory_order_release);
    return *this;
  }
  lifecycle(const lifecycle&) = delete;
  lifecycle& operator=(const lifecycle&) = delete;
  ~lifecycle() = default;

  lifecycle_state state() const {
    return state_.load(std::memory_order_acquire);
  }

  // Moves to `next` when the transition table allows it; otherwise returns
  // err() and the state is unchanged.
  qcore::result<void> transition(lifecycle_state next);

 private:
  std::atomic<lifecycle_state> state_{lifecycle_state::created};
};

}  // namespace qcore::host
