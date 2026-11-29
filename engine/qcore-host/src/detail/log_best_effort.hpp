// qcore::host::detail::log_best_effort_noexcept — best-effort logging
// for noexcept functions and COM callbacks (run #30:
// bugprone-exception-escape).
//
// A log call can throw (std::string allocation inside the message, the
// logger itself), so calling it directly from a noexcept function — a
// window move operation, a destructor, or a COM event handler whose
// outer catch(...) already caught the original failure — would let the
// exception escape. This helper runs the logging action inside an inner
// try; if the action throws, the failure is written to the debugger with
// OutputDebugStringA as a last resort instead of escaping. It never
// throws itself.
//
// The helper takes the logging action as a callable (not a pre-built
// message): building the message string is part of what can throw, so
// the construction must happen INSIDE the try, at the call site's
// lambda, not before the call.
//
// OutputDebugStringA comes from <windows.h> via webview2_include.hpp —
// this header includes the wrapper, never <windows.h> directly, so the
// isolation rule (plan §2.1: the wrapper is the single SDK-include
// point) still holds.
#pragma once

#include <utility>

#include "webview2_include.hpp"

namespace qcore::host::detail {

// Runs `action` (normally one log call); if it throws, writes a short
// diagnostic to the debugger instead of letting the exception escape a
// noexcept function or a COM boundary. Never throws.
template <typename Action>
void log_best_effort_noexcept(Action&& action) noexcept {
  try {
    action();
  } catch (...) {
    OutputDebugStringA("qcore-host: logging failed\n");
  }
}

}  // namespace qcore::host::detail
