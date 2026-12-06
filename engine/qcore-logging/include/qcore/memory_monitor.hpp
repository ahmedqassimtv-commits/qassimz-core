// qcore::memory_monitor — current-process memory snapshot (Phase 2).
// Windows: PSAPI GetProcessMemoryInfo. Linux: /proc/self/status.
// Other platforms: current_process_memory() returns kUnsupported.
#pragma once

#include <cstdint>

#include "qcore/result.hpp"

namespace qcore {

struct memory_snapshot {
  std::uint64_t working_set_bytes = 0;
  std::uint64_t private_bytes = 0;
  std::uint64_t peak_working_set_bytes = 0;
};

// Current-process memory usage. On Linux private_bytes is reported as
// VmRSS: /proc/self/status exposes no per-process private-bytes counter,
// so VmRSS is the documented approximation for that field.
// peak_working_set_bytes is the peak resident set on both
// platforms: PeakWorkingSetSize on Windows, VmHWM on Linux
// (F-20 — VmPeak is peak virtual memory, a different quantity).
qcore::result<memory_snapshot> current_process_memory();

}  // namespace qcore
