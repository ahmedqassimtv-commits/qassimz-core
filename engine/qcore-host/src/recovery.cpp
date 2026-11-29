// qcore::host::recovery — recovery state machine (Phase 3, Step 2).
// Pure logic, headless-testable. See recovery.hpp for the state semantics.
#include "qcore/host/recovery.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <utility>
#include <vector>

namespace qcore::host {

recovery::recovery() : recovery(recovery_options{}) {}

recovery::recovery(recovery_options options)
    : options_(std::move(options)) {}

recovery_action recovery::on_process_failed(process_failure_kind kind) {
  const std::chrono::steady_clock::time_point now = options_.clock();
  prune_old_failures(now);

  switch (kind) {
    case process_failure_kind::renderer:
    case process_failure_kind::frame: {
      failures_.push_back(now);
      ++total_failures_;
      if (failures_.size() >=
          static_cast<std::size_t>(options_.max_failures)) {
        state_ = recovery_state::failed;
        return recovery_action::show_fallback;
      }
      state_ = recovery_state::recovering;
      return recovery_action::reload;
    }
    case process_failure_kind::browser:
      // A browser-process failure is not recoverable in place. It is a
      // different failure class: it does not join the renderer failure
      // window and does not increment total_failures_.
      state_ = recovery_state::failed;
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
      return recovery_action::none;
  }
  return recovery_action::none;
}

void recovery::on_recovered() {
  if (state_ == recovery_state::healthy) {
    return;
  }
  state_ = recovery_state::healthy;
  failures_.clear();
  ++recovery_count_;
}

std::uint32_t recovery::failure_count() const {
  prune_old_failures(options_.clock());
  return static_cast<std::uint32_t>(failures_.size());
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
