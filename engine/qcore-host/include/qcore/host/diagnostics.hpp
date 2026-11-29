// qcore::host::diagnostics — memory sampling + diagnostics snapshot
// (Phase 3, Step 2).
//
// Pure logic except for qcore::current_process_memory() (Phase 2, PSAPI on
// Windows, /proc on Linux). `uptime_ms` is measured from library load (a
// file-scope steady_clock timestamp in diagnostics.cpp) — the closest
// available approximation of process start without platform code.
#pragma once

#include <cstdint>

#include "qcore/host/recovery.hpp"
#include "qcore/memory_monitor.hpp"
#include "qcore/result.hpp"

namespace qcore::host {

struct diagnostics_snapshot {
  qcore::memory_snapshot memory;  // working_set/private/peak bytes
  std::uint64_t uptime_ms = 0;
  std::uint32_t renderer_crashes = 0;  // recovery.total_failures()
  std::uint32_t recoveries = 0;        // recovery.recovery_count()
  // gpu/utility/unknown process failures (recovery.other_failures()).
  // Defaulted, so existing callers/tests are unaffected. Added in Step 3:
  // this closes the §6.4 "counted in diagnostics" gap for
  // gpu/utility/unknown failures, which previously had no snapshot field.
  std::uint32_t other_process_failures = 0;
};

qcore::result<diagnostics_snapshot> sample_diagnostics(
    const recovery& recovery_state_holder);

}  // namespace qcore::host
