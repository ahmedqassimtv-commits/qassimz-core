// qcore::memory_monitor — implementation (Phase 2).
#include "qcore/memory_monitor.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <psapi.h>
#elif defined(__linux__)
#include <cctype>
#include <fstream>
#include <string>
#include <utility>
#endif

namespace qcore {

namespace {

#if defined(__linux__)
// Parses a "<key>: <number> kB" line from /proc/self/status (e.g. "VmRSS:").
// Returns false when the line does not start with the key or carries no
// number; out_kilobytes is left untouched in that case.
bool parse_status_kilobytes(const std::string& line, const char* key,
                            std::uint64_t& out_kilobytes) {
  const std::string prefix = std::string(key) + ":";
  if (line.compare(0, prefix.size(), prefix) != 0) {
    return false;
  }
  std::size_t pos = prefix.size();
  while ((pos < line.size()) &&
         (std::isspace(static_cast<unsigned char>(line[pos])) != 0)) {
    ++pos;
  }
  std::uint64_t value = 0;
  bool any_digit = false;
  while ((pos < line.size()) &&
         (std::isdigit(static_cast<unsigned char>(line[pos])) != 0)) {
    value = (value * 10U) + static_cast<std::uint64_t>(line[pos] - '0');
    any_digit = true;
    ++pos;
  }
  if (!any_digit) {
    return false;
  }
  out_kilobytes = value;
  return true;
}
#endif

}  // namespace

qcore::result<memory_snapshot> current_process_memory() {
#if defined(_WIN32)
  PROCESS_MEMORY_COUNTERS_EX counters{};
  counters.cb = sizeof(counters);
  if (GetProcessMemoryInfo(GetCurrentProcess(),
                           reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                           sizeof(counters)) == 0) {
    return qcore::result<memory_snapshot>::err(qcore::make_error(
        qcore::errors::kInternal, "GetProcessMemoryInfo failed",
        "diagnostics"));
  }
  memory_snapshot snapshot;
  snapshot.working_set_bytes =
      static_cast<std::uint64_t>(counters.WorkingSetSize);
  snapshot.private_bytes = static_cast<std::uint64_t>(counters.PrivateUsage);
  snapshot.peak_working_set_bytes =
      static_cast<std::uint64_t>(counters.PeakWorkingSetSize);
  return qcore::result<memory_snapshot>::ok(snapshot);
#elif defined(__linux__)
  std::ifstream status("/proc/self/status");
  if (!status.is_open()) {
    return qcore::result<memory_snapshot>::err(qcore::make_error(
        qcore::errors::kInternal, "cannot open /proc/self/status",
        "diagnostics"));
  }
  memory_snapshot snapshot;
  bool saw_rss = false;
  bool saw_peak = false;
  std::string line;
  while (std::getline(status, line)) {
    std::uint64_t kilobytes = 0;
    if (parse_status_kilobytes(line, "VmRSS", kilobytes)) {
      snapshot.working_set_bytes = kilobytes * 1024U;
      // /proc/self/status has no private-bytes counter; VmRSS is the
      // documented approximation (see memory_monitor.hpp).
      snapshot.private_bytes = kilobytes * 1024U;
      saw_rss = true;
    } else if (parse_status_kilobytes(line, "VmHWM", kilobytes)) {
      // F-20: VmHWM is the peak resident set size — the Linux
      // counterpart of Windows PeakWorkingSetSize. VmPeak is
      // peak *virtual* memory and overstates the working set.
      snapshot.peak_working_set_bytes = kilobytes * 1024U;
      saw_peak = true;
    }
  }
  if (!saw_rss || !saw_peak) {
    return qcore::result<memory_snapshot>::err(qcore::make_error(
        qcore::errors::kInternal,
        "VmRSS/VmHWM missing from /proc/self/status", "diagnostics"));
  }
  return qcore::result<memory_snapshot>::ok(snapshot);
#else
  return qcore::result<memory_snapshot>::err(qcore::make_error(
      qcore::errors::kUnsupported,
      "memory monitoring is not supported on this platform", "diagnostics"));
#endif
}

}  // namespace qcore
