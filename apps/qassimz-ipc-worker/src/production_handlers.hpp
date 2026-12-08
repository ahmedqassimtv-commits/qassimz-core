// apps/qassimz-ipc-worker — production request handlers
// (Phase 06 Step 2).
//
// The worker.* handlers are the production surface the host
// supervisor drives: worker.ping proves liveness after the
// handshake (the supervisor expects its payload echoed back), and
// worker.shutdown is the graceful-stop request (reply "bye", set
// the shutdown flag, the worker loop drains and exits 0). Unlike
// demo.* (testing-only, demo_handlers.hpp), these are registered
// in every build — a production worker without worker.shutdown
// could only be stopped by force.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "document_payload.hpp"
#include "qcore/ipc/router.hpp"
#include "qcore/result.hpp"

namespace qassimz::worker {

// Registers worker.ping / worker.shutdown / image.open_document.
// `shutdown_requested` is set by worker.shutdown so the worker loop
// can drain and exit 0 (same mechanism as demo.shutdown).
inline qcore::result<void> register_production_handlers(
    qcore::ipc::router& router, bool& shutdown_requested) {
  auto ping_registered = router.register_handler(
      "worker.ping",
      [](const std::vector<std::uint8_t>& payload) {
        return qcore::result<std::vector<std::uint8_t>>::ok(payload);
      });
  if (!ping_registered.has_value()) {
    return ping_registered;
  }
  auto shutdown_registered = router.register_handler(
      "worker.shutdown",
      [&shutdown_requested](
          const std::vector<std::uint8_t>& /*payload*/) {
        shutdown_requested = true;
        return qcore::result<std::vector<std::uint8_t>>::ok(
            std::vector<std::uint8_t>{'b', 'y', 'e'});
      });
  if (!shutdown_registered.has_value()) {
    return shutdown_registered;
  }
  auto open_document_registered = router.register_handler(
      std::string(kOpenDocumentRequestType),
      handle_open_document,
      validate_open_document_payload);
  if (!open_document_registered.has_value()) {
    return open_document_registered;
  }
  return qcore::result<void>::ok();
}

}  // namespace qassimz::worker
