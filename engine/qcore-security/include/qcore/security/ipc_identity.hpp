// qcore::security::ipc_identity — Named Pipe client PID + token SID identity
// inspection and decision logic (Phase 05 PR 1, Instinct amendment 6).
//
// Pure C++20 public header: no <windows.h>, no HANDLE. Win32 inspection lives
// in src/ipc_identity_win32.cpp; decide_pipe_client is portable and unit-tested
// with synthetic inputs (wrong SID, unreadable token, PID mismatch, valid).
#pragma once

#include <cstdint>

#include "qcore/result.hpp"

namespace qcore::security {

struct pipe_client_identity {
  std::uint32_t pid = 0;
  bool token_readable = false;
  bool sid_matches_current_user = false;
};

// Pure decision function: when expected_pid != 0, rejects if pid == 0 or
// pid != expected_pid (kSecurityPeerPidMismatch). Unconditionally rejects when
// the client process token could not be read (kSecurityPeerTokenUnreadable) or
// when the client SID does not match the current user SID
// (kSecurityPeerSidMismatch) — even when expected_pid == 0 (PID check omitted).
qcore::result<void> decide_pipe_client(const pipe_client_identity& identity,
                                       std::uint32_t expected_pid);

// Inspects a connected Windows Named Pipe handle (opaque void* matching
// Win32 HANDLE): retrieves client PID via GetNamedPipeClientProcessId, opens
// the client process and token, and compares its TokenUser SID against the
// current process user SID. If the client process or token cannot be read
// (e.g. exited or higher-privilege peer), returns ok(identity) with
// token_readable=false so decide_pipe_client fails closed. Returns
// kUnsupported on non-Windows.
qcore::result<pipe_client_identity> inspect_pipe_client(
    void* native_pipe_handle);

}  // namespace qcore::security
