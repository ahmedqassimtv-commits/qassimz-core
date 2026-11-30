// qcore::ipc::detail::log_best_effort_noexcept — best-effort logging
// for noexcept functions (mirrors
// qcore::host::detail::log_best_effort_noexcept, pure-platform form).
//
// A log call can throw (std::string allocation inside the message, the
// logger itself), so calling it directly from a noexcept function would
// let the exception escape. This helper runs the logging action inside
// an inner try; if the action throws, the failure is swallowed — there
// is no debugger fallback on pure platforms, and the caller is
// noexcept. It never throws itself.
//
// The helper takes the logging action as a callable (not a pre-built
// message): building the message string is part of what can throw, so
// the construction must happen INSIDE the try, at the call site's
// lambda, not before the call.
//
// The (void)0 in the catch keeps the block non-empty for
// bugprone-empty-catch without any side effect.
#pragma once

#include <utility>

namespace qcore::ipc::detail {

template <typename Action>
void log_best_effort_noexcept(Action&& action) noexcept {
  try {
    action();
  } catch (...) {
    (void)0;
  }
}

}  // namespace qcore::ipc::detail
