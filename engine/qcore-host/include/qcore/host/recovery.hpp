// qcore::host::recovery — recovery state machine (Phase 3, Step 2).
//
// Pure logic, headless-testable. Rules (§5.6 / §6.4):
//   renderer/frame failure  -> reload (1st and 2nd failure within the window)
//   3rd failure in the window -> failed -> safe fallback page (show_fallback)
//   browser-process failure -> not recoverable in place -> shutdown (exit 4)
//   gpu/utility/unknown failure -> log only, no reload (action none),
//     but COUNTED in other_failures() (Step 3, user decision) so the
//     plan's §6.4 "counted in diagnostics" holds for these kinds too.
//   on_recovered()          -> healthy, failure history cleared
// Failures outside the window do not accumulate (the window is pruned on
// every failure). `failed` is sticky for renderer failures (further renderer
// failures still answer show_fallback) until on_recovered() resets it —
// that is the fallback page's Restart path (Step 3).
//
// State semantics (the plan's §6.4 narrative "healthy -> degraded ->
// recovering" describes one failure handling; the OBSERVABLE post-call state
// is recovering, because the reload starts immediately):
//   healthy    — no failures recorded in the current window.
//   degraded   — a gpu/utility/unknown failure was observed (no reload
//                warranted; the app keeps running).
//   recovering — a renderer/frame failure was observed and a reload was
//                requested; cleared by on_recovered().
//   failed     — failure budget exhausted (fallback) or browser-process
//                failure (shutdown).
//
// Time is injected through recovery_options::clock so tests can control it
// deterministically; the default is std::chrono::steady_clock::now().
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <string_view>
#include <vector>

namespace qcore::host {

// Fixed uint8_t bases (performance-enum-size): every enumerator fits in
// one byte; the default `int` base would waste three bytes per stored value.
enum class recovery_state : std::uint8_t { healthy, degraded, recovering, failed };

enum class process_failure_kind : std::uint8_t { renderer, frame, browser, utility, gpu, unknown };

enum class recovery_action : std::uint8_t { none, reload, show_fallback, shutdown };

inline constexpr std::string_view recovery_state_name(
    recovery_state state) noexcept {
  switch (state) {
    case recovery_state::healthy:
      return "healthy";
    case recovery_state::degraded:
      return "degraded";
    case recovery_state::recovering:
      return "recovering";
    case recovery_state::failed:
      return "failed";
  }
  return "unknown";
}

inline constexpr std::string_view recovery_action_name(
    recovery_action action) noexcept {
  switch (action) {
    case recovery_action::none:
      return "none";
    case recovery_action::reload:
      return "reload";
    case recovery_action::show_fallback:
      return "show_fallback";
    case recovery_action::shutdown:
      return "shutdown";
  }
  return "unknown";
}

struct recovery_options {
  std::uint32_t max_failures = 3;       // N in "N failures in T seconds"
  std::uint32_t window_seconds = 60;    // T in "N failures in T seconds"
  std::function<std::chrono::steady_clock::time_point()> clock = [] {
    return std::chrono::steady_clock::now();
  };
};

class recovery {
 public:
  recovery();
  explicit recovery(recovery_options options);

  recovery_state state() const { return state_; }

  // Records a process failure and returns the action the host must take.
  recovery_action on_process_failed(process_failure_kind kind);

  // Called when a reload (or a fallback restart) succeeded: back to
  // healthy, failure history cleared. No-op when already healthy.
  void on_recovered();

  // Failures currently inside the window (pruned as of now).
  std::uint32_t failure_count() const;
  // All renderer/frame failures ever recorded (diagnostics: renderer_crashes).
  std::uint32_t total_failures() const { return total_failures_; }
  // Successful recoveries (diagnostics: recoveries).
  std::uint32_t recovery_count() const { return recovery_count_; }
  // All gpu/utility/unknown failures ever recorded (diagnostics:
  // other_process_failures). Counts ALL such failures ever — not
  // windowed, and NOT reset by on_recovered() (unlike the renderer
  // failure window, which on_recovered() clears). Added in Step 3.
  std::uint32_t other_failures() const { return other_failures_; }

 private:
  void prune_old_failures(std::chrono::steady_clock::time_point now) const;

  recovery_options options_;
  recovery_state state_ = recovery_state::healthy;
  mutable std::vector<std::chrono::steady_clock::time_point> failures_;
  std::uint32_t total_failures_ = 0;
  std::uint32_t recovery_count_ = 0;
  std::uint32_t other_failures_ = 0;
};

}  // namespace qcore::host
