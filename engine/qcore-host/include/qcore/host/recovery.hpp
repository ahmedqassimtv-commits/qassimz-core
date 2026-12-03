// qcore::host::recovery — recovery state machine (Phase 3, Step 2).
//
// Pure logic, headless-testable. Rules (§5.6 / §6.4):
//   renderer/frame failure  -> reload (1st and 2nd failure within the window)
//   3rd failure in the window -> failed -> safe fallback page (show_fallback)
//   browser-process failure -> not recoverable in place -> shutdown (exit 4)
//   gpu/utility/unknown failure -> log only, no reload (action none),
//     but COUNTED in other_failures() (Step 3, user decision) so the
//     plan's §6.4 "counted in diagnostics" holds for these kinds too.
//   on_recovered()          -> healthy; the failure window clears only
//     after the renderer stays healthy for stability_seconds (default
//     30) — the stability gate (v0.2.1). Clearing is LAZY: on_recovered()
//     only records the recovery instant; the window is actually cleared
//     at the first on_process_failed() / failure_count() call at or
//     after the stability deadline. No timers run in this pure layer.
//     stability_seconds == 0 restores the legacy behaviour (window
//     cleared immediately inside on_recovered()). A new
//     renderer/frame/browser failure inside the stability period
//     cancels the pending clear outright — the renderer was not
//     healthy for the full period, so the old recovery instant must
//     never clear the window later; the next on_recovered() starts
//     a fresh stability period.
// Failures outside the window do not accumulate (the window is pruned on
// every failure). `failed` is sticky for renderer failures (further renderer
// failures still answer show_fallback) until on_recovered() resets it —
// that is the fallback page's Restart path (Step 3). The stability gate
// is what makes the budget flap-proof: fail -> recover -> fail inside
// the stability period keeps counting toward the same budget instead of
// starting a fresh window on every recovery.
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
// deterministically. The clock MUST be monotonic (steady_clock semantics,
// never a wall clock): window pruning and the stability gate compare
// elapsed durations, and a clock that jumps backwards would corrupt both.
// The default is std::chrono::steady_clock::now(). A test clock that
// moves backwards is tolerated defensively (elapsed time reads as
// negative, so nothing clears early), but production clocks must not.
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string_view>
#include <vector>

#include "qcore/logging.hpp"
#include "qcore/result.hpp"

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
  // Healthy time required after on_recovered() before the failure
  // window clears (the stability gate). 0 = legacy behaviour: the
  // window clears immediately inside on_recovered(). Negative values
  // are rejected (validate_recovery_options / recovery::create).
  std::int32_t stability_seconds = 30;
  // Monotonic clock (steady_clock semantics — see the header note).
  std::function<std::chrono::steady_clock::time_point()> clock = [] {
    return std::chrono::steady_clock::now();
  };
  // Non-owning; may be null (no logging then). When set, every state
  // transition logs the budget counts (failures in window, totals).
  qcore::logging::logger* logger = nullptr;
};

// Validates recovery_options without constructing: stability_seconds
// must be >= 0. Returns err() (kInvalidArgument) otherwise.
// recovery::create() enforces the same rule by returning the
// error (HOST-10), so an invalid options value can never silently
// drive the state machine.
qcore::result<void> validate_recovery_options(
    const recovery_options& options);

class recovery {
 public:
  recovery();
  // HOST-10: the constructor never throws. Invalid options fall
  // back to the defaults; use create() for the checked path.
  explicit recovery(recovery_options options);

  // HOST-10 (Breaking Change): checked construction — invalid
  // options return err(kInvalidArgument) instead of the
  // constructor throwing std::invalid_argument.
  static qcore::result<recovery> create(recovery_options options);

  recovery_state state() const { return state_; }

  // Records a process failure and returns the action the host must take.
  // Applies the lazy stability clear first (see on_recovered()).
  recovery_action on_process_failed(process_failure_kind kind);

  // Called when a reload (or a fallback restart) succeeded: back to
  // healthy. The failure window is NOT cleared here unless
  // stability_seconds == 0 (legacy): with a positive stability period
  // this only records the recovery instant, and the window clears
  // lazily at the first on_process_failed() / failure_count() call at
  // or after recovered_at + stability_seconds. No-op when already
  // healthy.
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
  // Lazy stability clear: when a recovery is pending and `now` is at
  // or past recovered_at + stability_seconds, clears the failure
  // window and the pending marker. A backwards-moving clock yields a
  // negative elapsed time and clears nothing.
  void apply_stability_clear(std::chrono::steady_clock::time_point now) const;
  void log_transition(qcore::logging::level severity,
                      const std::string& message,
                      std::vector<qcore::logging::field> extra_fields) const;

  recovery_options options_;
  recovery_state state_ = recovery_state::healthy;
  mutable std::vector<std::chrono::steady_clock::time_point> failures_;
  // Set by on_recovered() while a stability clear is pending.
  mutable std::optional<std::chrono::steady_clock::time_point> recovered_at_;
  std::uint32_t total_failures_ = 0;
  std::uint32_t recovery_count_ = 0;
  std::uint32_t other_failures_ = 0;
};

}  // namespace qcore::host
