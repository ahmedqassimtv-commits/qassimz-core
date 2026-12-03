// Portable IPC client identity decision logic (Phase 05 PR 1, amendment 6).
#include "qcore/security/ipc_identity.hpp"

#include <string>

#include "qcore/error.hpp"
#include "qcore/security/errors.hpp"

namespace qcore::security {
namespace {

qcore::error identity_error(int code, const std::string& message) {
  return qcore::make_error(code, message, "qcore.security");
}

}  // namespace

qcore::result<void> decide_pipe_client(const pipe_client_identity& identity,
                                       std::uint32_t expected_pid) {
  if (expected_pid == 0) {
    return qcore::result<void>::err(identity_error(
        qcore::errors::kInvalidArgument,
        "expected_pid must be non-zero for pipe client verification"));
  }
  if (identity.pid == 0 || identity.pid != expected_pid) {
    return qcore::result<void>::err(identity_error(
        errors::kSecurityPeerPidMismatch,
        "pipe client PID does not match expected worker PID"));
  }
  if (!identity.token_readable) {
    return qcore::result<void>::err(identity_error(
        errors::kSecurityPeerTokenUnreadable,
        "pipe client process token could not be read"));
  }
  if (!identity.sid_matches_current_user) {
    return qcore::result<void>::err(identity_error(
        errors::kSecurityPeerSidMismatch,
        "pipe client user SID does not match current user"));
  }
  return qcore::result<void>::ok();
}

}  // namespace qcore::security
