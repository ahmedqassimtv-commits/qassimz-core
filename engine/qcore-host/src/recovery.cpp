// qcore::host::recovery — recovery state machine (Phase 3, Step 2).
// Pure logic, headless-testable. See recovery.hpp for the state semantics
// and the stability-gate / lazy-clear rules (v0.2.1).
#include "qcore/host/recovery.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/logging.hpp"

namespace qcore::host {
namespace {

constexpr const char* kLogSource = "qcore.host.recovery";

std::string count_text(std::uint32_t value) {
  return std::to_string(value);
}

}  // namespace

qcore::result<void> validate_recovery_options(
    const recovery_options& options) {
  // HOST-06: a zero budget or zero window silently disables the
  // recovery policy (max_failures 0 shows the fallback on the
  // first failure; window_seconds 0 prunes every failure
  // instantly so the budget never exhausts). Both are
  // misconfigurations, rejected here.
  if (options.max_failures == 0U) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "max_failures must be >= 1",
        "qcore.host.recovery"));
  }
  if (options.window_seconds == 0U) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "window_seconds must be >= 1",
        "qcore.host.recovery"));
  }
  if (options.stability_seconds < 0) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "stability_seconds must be >= 0 (0 = legacy immediate clear)",
        "qcore.host.recovery"));
  }
  return qcore::result<void>::ok();
}

recovery::recovery() : recovery(recovery_options{}) {}

recovery::recovery(recovery_options options)
    : options_(std::move(options)) {
  // HOST-10: no exceptions from the constructor — invalid options
  // fall back to the defaults (create() is the checked path).
  if (!validate_recovery_options(options_).has_value()) {
    options_ = recovery_options{};
  }
}

qcore::result<recovery> recovery::create(recovery_options options) {
  const qcore::result<void> valid = validate_recovery_options(options);
  if (!valid.has_value()) {
    return qcore::result<recovery>::err(valid.error());
  }
  return qcore::result<recovery>::ok(recovery(std::move(options)));
}

recovery_action recovery::on_process_failed(process_failure_kind kind) {
  const std::chrono::steady_clock::time_point now = options_.clock();
  // Lazy stability clear first: a renderer that stayed healthy past
  // the stability deadline starts this failure from an empty window;
  // one that flapped inside the stability period keeps counting.
  apply_stability_clear(now);
  prune_old_failures(now);

  switch (kind) {
    case process_failure_kind::renderer:
    case process_failure_kind::frame: {
      // A new failure cancels any pending stability clear: the
      // renderer did not stay healthy, so the old recovery instant
      // must never clear the window later. The next on_recovered()
      // starts a fresh stability period.
      recovered_at_.reset();
      failures_.push_back(now);
      ++total_failures_;
      if (failures_.size() >=
          static_cast<std::size_t>(options_.max_failures)) {
        state_ = recovery_state::failed;
        log_transition(qcore::logging::level::warning,
                       "recovery budget exhausted",
                       {{"action",
                         std::string(recovery_action_name(
                             recovery_action::show_fallback))}});
        return recovery_action::show_fallback;
      }
      state_ = recovery_state::recovering;
      log_transition(qcore::logging::level::info,
                     "renderer failure recorded",
                     {{"action", std::string(recovery_action_name(
                                     recovery_action::reload))}});
      return recovery_action::reload;
    }
    case process_failure_kind::browser:
      // A browser-process failure is not recoverable in place. It is a
      // different failure class: it does not join the renderer failure
      // window and does not increment total_failures_. It still
      // cancels a pending stability clear (the app is shutting down;
      // nothing is healthy).
      recovered_at_.reset();
      state_ = recovery_state::failed;
      log_transition(qcore::logging::level::error,
                     "browser process failure",
                     {{"action", std::string(recovery_action_name(
                                     recovery_action::shutdown))}});
      return recovery_action::shutdown;
    case process_failure_kind::utility:
    case process_failure_kind::gpu:
    case process_failure_kind::unknown:
      // Counted, not windowed, and never reset by on_recovered() (Step 3):
      // the plan's §6.4 counts gpu/utility failures in diagnostics, and
      // the count must survive a later recovery.
      ++other_failures_;
      if (state_ == recovery_state::healthy) {
        state_ = recovery_state::degraded;
      }
      log_transition(qcore::logging::level::info,
                     "non-renderer process failure counted",
                     {{"action", std::string(recovery_action_name(
                                     recovery_action::none))}});
      return recovery_action::none;
  }
  return recovery_action::none;
}

void recovery::on_recovered() {
  if (state_ == recovery_state::healthy) {
    return;
  }
  state_ = recovery_state::healthy;
  ++recovery_count_;
  if (options_.stability_seconds == 0) {
    // Legacy behaviour: the window clears immediately.
    failures_.clear();
    recovered_at_.reset();
    log_transition(qcore::logging::level::info, "renderer recovered", {});
    return;
  }
  // Stability gate: record the recovery instant only. The window
  // clears lazily once the renderer has stayed healthy for
  // stability_seconds (apply_stability_clear).
  recovered_at_ = options_.clock();
  log_transition(qcore::logging::level::info,
                 "renderer recovered (stability pending)",
                 {{"stability_seconds",
                   std::to_string(options_.stability_seconds)}});
}

std::uint32_t recovery::failure_count() const {
  const std::chrono::steady_clock::time_point now = options_.clock();
  apply_stability_clear(now);
  prune_old_failures(now);
  return static_cast<std::uint32_t>(failures_.size());
}

void recovery::apply_stability_clear(
    std::chrono::steady_clock::time_point now) const {
  if (!recovered_at_.has_value()) {
    return;
  }
  const std::chrono::seconds stability{options_.stability_seconds};
  // A backwards-moving clock yields a negative elapsed time, which
  // is < stability: nothing clears early.
  if ((now - *recovered_at_) < stability) {
    return;
  }
  const std::size_t cleared = failures_.size();
  failures_.clear();
  recovered_at_.reset();
  if (options_.logger != nullptr) {
    options_.logger->log(
        qcore::logging::level::info, "stability window cleared",
        kLogSource,
        {{"cleared_failures", std::to_string(cleared)},
         {"total_failures", count_text(total_failures_)},
         {"recovery_count", count_text(recovery_count_)},
         {"stability_seconds",
          std::to_string(options_.stability_seconds)}});
  }
}

void recovery::log_transition(
    qcore::logging::level severity, const std::string& message,
    std::vector<qcore::logging::field> extra_fields) const {
  if (options_.logger == nullptr) {
    return;
  }
  std::vector<qcore::logging::field> fields = {
      {"state", std::string(recovery_state_name(state_))},
      {"failures_in_window",
       std::to_string(static_cast<std::uint32_t>(failures_.size()))},
      {"total_failures", count_text(total_failures_)},
      {"recovery_count", count_text(recovery_count_)},
      {"other_failures", count_text(other_failures_)},
  };
  fields.insert(fields.end(), std::make_move_iterator(extra_fields.begin()),
                std::make_move_iterator(extra_fields.end()));
  options_.logger->log(severity, message, kLogSource, std::move(fields));
}

void recovery::prune_old_failures(
    std::chrono::steady_clock::time_point now) const {
  const std::chrono::seconds window{static_cast<std::chrono::seconds::rep>(
      options_.window_seconds)};
  failures_.erase(
      std::remove_if(failures_.begin(), failures_.end(),
                     [now, window](
                         const std::chrono::steady_clock::time_point t) {
                       return (now - t) > window;
                     }),
      failures_.end());
}

}  // namespace qcore::host
