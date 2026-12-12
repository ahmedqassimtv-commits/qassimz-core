// engine/qcore-host/tests/host_test_wait.hpp — waiting for a host to start,
// without measuring the machine.
//
// A cold WebView2 composition controller took 25.9 s inside one CI run
// (48863195940: "startup hop: controller created elapsed_ms=26448
// step_ms=25946"), which is longer than any fixed bound a test can reasonably
// carry. A test that waits N seconds for `running` therefore fails on the
// runner, not on the code, and reports a timeout instead of the host's own
// verdict.
//
// These helpers wait for the outcome instead: the host is running, or the host
// has failed startup and run() has returned. The ceiling exists only so a
// genuinely stuck host still ends the test; it is not a bound the code is
// expected to meet.
#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

#include "qcore/host/host.hpp"

namespace qcore::host::test {

// What startup settled as. `degraded` is the host staying alive without its
// web layer: a legitimate outcome on a slow or loaded machine, and not a test
// failure - the host's own log line names the hop and the elapsed time.
enum class startup_outcome : std::uint8_t {
  running,
  degraded,
  failed,
  timed_out
};

constexpr int kStartupOutcomeCeilingSeconds = 180;

template <typename Host>
startup_outcome wait_for_startup_outcome(Host* host_instance,
                                         const std::atomic<int>& exit_code) {
  const auto ceiling = std::chrono::steady_clock::now() +
                       std::chrono::seconds(kStartupOutcomeCeilingSeconds);
  while (std::chrono::steady_clock::now() < ceiling) {
    if (exit_code.load(std::memory_order_acquire) != -1) {
      return startup_outcome::failed;
    }
    if (host_instance->current_state() == lifecycle_state::running) {
      return startup_outcome::running;
    }
    if (host_instance->current_state() == lifecycle_state::degraded) {
      return startup_outcome::degraded;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return startup_outcome::timed_out;
}

// Where startup got to, for the message a failing test prints.
inline std::string startup_progress_report(host* host_instance) {
  const startup_progress progress = host_instance->startup_progress_for_test();
  std::string report = "last startup hop: ";
  report += startup_hop_name(progress.last_hop);
  report += " after ";
  report += std::to_string(progress.elapsed_ms);
  report += "ms";
  return report;
}

// The recorded startup failure, with the checks a failing test must make: the
// host named the stall, rather than the test timing out. Returns the message to
// put in the failure text.
inline std::string startup_failure_report(host* host_instance) {
  if (host_instance == nullptr) {
    return "startup failed but the host object was never published";
  }
  const std::string recorded = host_instance->startup_failure_message_for_test();
  return recorded.empty() ? std::string("startup failed with no recorded message")
                          : recorded;
}

}  // namespace qcore::host::test
