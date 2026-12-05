#include "registration.hpp"

#include "demo_handlers.hpp"
#include "production_handlers.hpp"

namespace qassimz::worker {

qcore::result<void> register_worker_handlers(qcore::ipc::router& router,
                                             bool& shutdown_requested) {
  const auto production =
      register_production_handlers(router, shutdown_requested);
  if (!production.has_value()) {
    return production;
  }
  return register_demo_handlers(router, shutdown_requested);
}

}  // namespace qassimz::worker
