#pragma once

#include "qcore/ipc/router.hpp"
#include "qcore/result.hpp"

namespace qassimz::worker {

// The one registration entry point both worker executables use
// (D-04): production handlers always; demo handlers only when
// QASSIMZ_TESTING is defined (the qassimz-ipc-worker-test target
// alone). The production object library compiles this TU without
// the define, so the shipped binary's registration is exactly
// what qassimz-ipc-worker-prod-tests exercises.
qcore::result<void> register_worker_handlers(qcore::ipc::router& router,
                                             bool& shutdown_requested);

}  // namespace qassimz::worker
