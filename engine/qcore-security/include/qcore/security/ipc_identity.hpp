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

// SEC-07: why the client token could not be read. Every value still
// fails closed in decide_pipe_client, but the reasons are no longer
// flattened into one opaque token_readable=false: operators (and
// tests) can tell a disconnected client from an impersonation
// refusal from a PID that changed under inspection.
enum class token_unreadable_reason : std::uint8_t {
  none = 0,               // token was read (token_readable == true)
  impersonation_failed,   // ImpersonateNamedPipeClient failed
  token_open_failed,      // OpenThreadToken on the impersonated client failed
  sid_read_failed,        // TokenUser SID could not be read/validated
  pid_changed,            // client PID changed during inspection (PID reuse)
};

struct pipe_client_identity {
  std::uint32_t pid = 0;
  bool token_readable = false;
  bool sid_matches_current_user = false;
  token_unreadable_reason unreadable_reason = token_unreadable_reason::none;
  std::uint32_t token_win32_error = 0;  // Win32 code behind the reason, if any
};

// Pure decision function: when expected_pid != 0, rejects if pid == 0 or
// pid != expected_pid (kSecurityPeerPidMismatch). Unconditionally rejects when
// the client process token could not be read (kSecurityPeerTokenUnreadable) or
// when the client SID does not match the current user SID
// (kSecurityPeerSidMismatch) — even when expected_pid == 0 (PID check omitted).
qcore::result<void> decide_pipe_client(const pipe_client_identity& identity,
                                       std::uint32_t expected_pid);

// Inspects a connected Windows Named Pipe handle (opaque void* matching
// Win32 HANDLE): retrieves the client PID via GetNamedPipeClientProcessId
// and reads the client TokenUser SID by impersonating the pipe client
// (ImpersonateNamedPipeClient + OpenThreadToken), so the SID is bound to
// the pipe handle by the kernel — never resolved through a PID that could
// have been reused by another process (SEC-07). The PID is re-read after
// impersonation; a change is reported as pid_changed. If the token cannot
// be read, returns ok(identity) with token_readable=false and a
// distinguished unreadable_reason so decide_pipe_client fails closed with
// a precise error. Returns kUnsupported on non-Windows.
qcore::result<pipe_client_identity> inspect_pipe_client(
    void* native_pipe_handle);

}  // namespace qcore::security
