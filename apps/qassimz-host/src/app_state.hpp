// apps/qassimz-host — app.get_state payload (UI-to-engine contract, APP-1).
//
// Pure and portable: no Win32, no WebView2, no host types, so this module
// builds and tests on every platform the app suites run on. main.cpp fills a
// snapshot from what the host already exposes (host::current_state(),
// host::storage_status(), host::worker_status()) and this module turns it
// into the payload the Home screen reads. The slice adds a bridge type, not
// engine API.
//
// Contract shape (MovieDraft-UI-Engine-Contract, APP-1), request {}:
//   {"contract_version": 1,
//    "lifecycle": "running",
//    "storage": {"enabled": true, "degraded": false, "notes": ""},
//    "worker": {"enabled": true, "state": "running", "restart_count": 0,
//               "degraded": false, "failure_reason": "", "last_error": "",
//               "dropped_log_lines": 0},
//    "project_open": false}
//
// Three choices in that shape are deliberate:
//   - `notes` is ONE string whose lines are separated by '\n'. Protocol v1
//     carries no JSON arrays, and the notes are display text: a "0".."N"
//     object plus a count would add a reader loop and no information. The UI
//     splits the string for display only.
//   - `project_open` is false, not absent and not an error. APP-1 ships no
//     project session: project.create / project.open and the project state
//     that would set this flag are APP-2 work, so nothing in this build can
//     open a project and the honest answer is "no". The field is the
//     contract's, and a UI that asks before APP-2 lands gets the truth rather
//     than a handler_failed it would have to special-case.
//   - `lifecycle` is the lifecycle machine's own name
//     (lifecycle_state_name()), never a re-worded state: the UI and the logs
//     then read the same vocabulary.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/json/json.hpp"

namespace qassimz::host_app {

// The request type this module answers (protocol v1 `type` field).
inline constexpr std::string_view kAppGetStateRequestType = "app.get_state";

// The UI contract version this payload speaks.
inline constexpr std::int64_t kUiContractVersion = 1;

// `lifecycle` when there is no host to ask. lifecycle_state_name() already
// uses this word for a value outside the machine's six states, so the UI sees
// one vocabulary; it is a named absence, never a guess at a real state.
inline constexpr std::string_view kUnknownLifecycle = "unknown";

// Plain snapshot of what the host exposes. No host type crosses this header,
// which is what keeps the payload builder testable off Windows.
struct app_state_snapshot {
  std::string lifecycle = std::string(kUnknownLifecycle);
  bool storage_enabled = false;
  bool storage_degraded = false;
  std::string storage_notes;  // '\n'-separated lines; "" when there are none
  bool worker_enabled = false;
  std::string worker_state = "disabled";
  std::uint32_t worker_restart_count = 0;
  bool worker_degraded = false;
  std::string worker_failure_reason;
  std::string worker_last_error;
  std::uint64_t worker_dropped_log_lines = 0;
  bool project_open = false;
};

// The app.get_state payload for `snapshot`, in the contract's field order.
[[nodiscard]] qcore::json::value app_state_payload(
    const app_state_snapshot& snapshot);

// host_storage_status::notes as the payload's single string: one line per
// note, '\n' between them, no trailing separator, "" for an empty list.
[[nodiscard]] std::string join_storage_notes(
    const std::vector<std::string>& notes);

}  // namespace qassimz::host_app
