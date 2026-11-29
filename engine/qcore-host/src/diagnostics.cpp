// qcore::host::diagnostics — memory sampling + diagnostics snapshot
// (Phase 3, Step 2). `uptime_ms` is measured from library load (the
// file-scope timestamp below) — the closest available approximation of
// process start without platform code.
#include "qcore/host/diagnostics.hpp"

#include <chrono>
#include <cstdint>

#include "qcore/memory_monitor.hpp"
#include "qcore/result.hpp"

namespace {

// Process-start approximation: captured once, when this translation unit
// is loaded.
const std::chrono::steady_clock::time_point kLibraryLoadTime =
    std::chrono::steady_clock::now();

}  // namespace

namespace qcore::host {

qcore::result<diagnostics_snapshot> sample_diagnostics(
    const recovery& recovery_state_holder) {
  const qcore::result<qcore::memory_snapshot> memory =
      qcore::current_process_memory();
  if (!memory.has_value()) {
    return qcore::result<diagnostics_snapshot>::err(memory.error());
  }

  diagnostics_snapshot snapshot;
  snapshot.memory = memory.value();
  snapshot.uptime_ms = static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - kLibraryLoadTime)
          .count());
  snapshot.renderer_crashes = recovery_state_holder.total_failures();
  snapshot.recoveries = recovery_state_holder.recovery_count();
  // Closes the §6.4 "counted in diagnostics" gap for gpu/utility/unknown
  // failures (Step 3 counter).
  snapshot.other_process_failures = recovery_state_holder.other_failures();
  return qcore::result<diagnostics_snapshot>::ok(snapshot);
}

}  // namespace qcore::host
