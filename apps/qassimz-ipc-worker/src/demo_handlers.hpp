// apps/qassimz-ipc-worker — demo request handlers (APP-01, defect
// sweep Commit 10).
//
// The demo.* handlers exist for tests and manual bring-up ONLY:
// they are registered exclusively under QASSIMZ_TESTING (defined
// for test builds — see the worker CMakeLists). A production build
// registers NOTHING here, so demo.echo / demo.delay / demo.shutdown
// answer unknown_type like any unregistered type, and the worker
// has no shutdown-by-request path at all.
#pragma once

#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

#include "qcore/ipc/router.hpp"
#include "qcore/result.hpp"

namespace qassimz::worker {

// Registers the demo handlers when QASSIMZ_TESTING is defined;
// registers nothing (and succeeds) otherwise. `shutdown_requested`
// is set by demo.shutdown so the worker loop can drain and exit 0.
inline qcore::result<void> register_demo_handlers(
    qcore::ipc::router& router, bool& shutdown_requested) {
#ifdef QASSIMZ_TESTING
  const auto echo_registered = router.register_handler(
      "demo.echo",
      [](const std::vector<std::uint8_t>& payload) {
        return qcore::result<std::vector<std::uint8_t>>::ok(payload);
      });
  if (!echo_registered.has_value()) {
    return echo_registered;
  }
  const auto delay_registered = router.register_handler(
      "demo.delay",
      [](const std::vector<std::uint8_t>& payload) {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        return qcore::result<std::vector<std::uint8_t>>::ok(payload);
      });
  if (!delay_registered.has_value()) {
    return delay_registered;
  }
  const auto shutdown_registered = router.register_handler(
      "demo.shutdown",
      [&shutdown_requested](
          const std::vector<std::uint8_t>& /*payload*/) {
        shutdown_requested = true;
        return qcore::result<std::vector<std::uint8_t>>::ok(
            std::vector<std::uint8_t>{'b', 'y', 'e'});
      });
  if (!shutdown_registered.has_value()) {
    return shutdown_registered;
  }
#else
  static_cast<void>(router);
  static_cast<void>(shutdown_requested);
#endif
  return qcore::result<void>::ok();
}

}  // namespace qassimz::worker
