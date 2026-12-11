// apps/qassimz-host — app.get_state payload builder (APP-1).
//
// Pure: builds the contract's payload from a plain snapshot. The host values
// are read in main.cpp (the only place that may include host.hpp) and the
// shape lives here, where the tests reach it.

#include "app_state.hpp"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace qassimz::host_app {

std::string join_storage_notes(const std::vector<std::string>& notes) {
  std::string joined;
  for (const std::string& note : notes) {
    if (!joined.empty()) {
      joined.push_back('\n');
    }
    joined += note;
  }
  return joined;
}

qcore::json::value app_state_payload(const app_state_snapshot& snapshot) {
  // Field order is the contract's, and it is stable: the UI's fixture and the
  // bridge tests both read the serialized text.
  const qcore::json::value storage = qcore::json::value::object({
      {"enabled", qcore::json::value::boolean(snapshot.storage_enabled)},
      {"degraded", qcore::json::value::boolean(snapshot.storage_degraded)},
      {"notes", qcore::json::value::string(snapshot.storage_notes)},
  });
  const qcore::json::value worker = qcore::json::value::object({
      {"enabled", qcore::json::value::boolean(snapshot.worker_enabled)},
      {"state", qcore::json::value::string(snapshot.worker_state)},
      {"restart_count",
       qcore::json::value::unsigned_integer(
           static_cast<std::uint64_t>(snapshot.worker_restart_count))},
      {"degraded", qcore::json::value::boolean(snapshot.worker_degraded)},
      {"failure_reason",
       qcore::json::value::string(snapshot.worker_failure_reason)},
      {"last_error", qcore::json::value::string(snapshot.worker_last_error)},
      {"dropped_log_lines",
       qcore::json::value::unsigned_integer(
           snapshot.worker_dropped_log_lines)},
  });
  return qcore::json::value::object({
      {"contract_version", qcore::json::value::integer(kUiContractVersion)},
      {"lifecycle", qcore::json::value::string(snapshot.lifecycle)},
      {"storage", storage},
      {"worker", worker},
      {"project_open", qcore::json::value::boolean(snapshot.project_open)},
  });
}

}  // namespace qassimz::host_app
