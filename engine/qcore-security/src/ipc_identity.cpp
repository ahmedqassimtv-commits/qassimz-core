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
  // D-11: an expected PID of 0 is a configuration failure, not a
  // skip — it used to accept any peer, contradicting the mandatory
  // PID check. Fail closed.
  if (expected_pid == 0) {
    return qcore::result<void>::err(identity_error(
        errors::kSecurityPeerPidMismatch,
        "expected pipe client PID is 0 (no peer is pinned)"));
  }
  if (identity.pid == 0 || identity.pid != expected_pid) {
    return qcore::result<void>::err(identity_error(
        errors::kSecurityPeerPidMismatch,
        "pipe client PID does not match expected worker PID"));
  }
  if (!identity.token_readable) {
    // SEC-07: the failure reason travels with the error so a
    // disconnected client, an impersonation refusal, and a reused
    // PID are distinguishable in logs and tests.
    std::string reason;
    switch (identity.unreadable_reason) {
      case token_unreadable_reason::impersonation_failed:
        reason = "pipe client impersonation failed";
        break;
      case token_unreadable_reason::token_open_failed:
        reason = "pipe client impersonation token could not be opened";
        break;
      case token_unreadable_reason::sid_read_failed:
        reason = "pipe client TokenUser SID could not be read";
        break;
      case token_unreadable_reason::pid_changed:
        reason = "pipe client PID changed during identity inspection";
        break;
      case token_unreadable_reason::none:
        reason = "pipe client process token could not be read";
        break;
    }
    if (identity.token_win32_error != 0) {
      reason += " (win32=" + std::to_string(identity.token_win32_error) + ")";
    }
    return qcore::result<void>::err(
        identity_error(errors::kSecurityPeerTokenUnreadable, reason));
  }
  if (!identity.sid_matches_current_user) {
    return qcore::result<void>::err(identity_error(
        errors::kSecurityPeerSidMismatch,
        "pipe client user SID does not match current user"));
  }
  return qcore::result<void>::ok();
}

}  // namespace qcore::security
