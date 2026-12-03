// Non-Windows stub for inspect_pipe_client (Phase 05 PR 1).
#include "qcore/security/ipc_identity.hpp"

#include "qcore/error.hpp"

namespace qcore::security {

qcore::result<pipe_client_identity> inspect_pipe_client(
    void* /*native_pipe_handle*/) {
  return qcore::result<pipe_client_identity>::err(qcore::make_error(
      qcore::errors::kUnsupported,
      "inspect_pipe_client is only supported on Windows", "qcore.security"));
}

}  // namespace qcore::security
