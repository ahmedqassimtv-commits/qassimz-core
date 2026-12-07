// Windows implementation of qcore::security::inspect_pipe_client
// (Phase 05 PR 1; design record: docs/PHASE_05_SECURITY_AND_STORAGE.md).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <string>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/security/ipc_identity.hpp"
#include "qcore/security/process_hardening.hpp"

namespace qcore::security {
namespace {

qcore::error win32_identity_error(int code, const std::string& what,
                                  DWORD win32_code) {
  return qcore::make_error(
      code, what + " (win32=" + std::to_string(win32_code) + ")",
      "qcore.security");
}

bool read_token_user_sid(HANDLE token_handle,
                         std::vector<std::uint8_t>& sid_out) {
  DWORD size = 0;
  static_cast<void>(
      ::GetTokenInformation(token_handle, TokenUser, nullptr, 0, &size));
  if (::GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0) {
    return false;
  }
  std::vector<std::uint8_t> buffer(static_cast<std::size_t>(size));
  if (::GetTokenInformation(token_handle, TokenUser, buffer.data(), size,
                            &size) == FALSE) {
    return false;
  }
  const auto* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());
  if (user->User.Sid == nullptr || ::IsValidSid(user->User.Sid) == FALSE) {
    return false;
  }
  const DWORD sid_len = ::GetLengthSid(user->User.Sid);
  sid_out.resize(static_cast<std::size_t>(sid_len));
  return ::CopySid(sid_len, sid_out.data(), user->User.Sid) != FALSE;
}

}  // namespace

qcore::result<pipe_client_identity> inspect_pipe_client(
    void* native_pipe_handle) {
  if (native_pipe_handle == nullptr ||
      native_pipe_handle == INVALID_HANDLE_VALUE) {
    return qcore::result<pipe_client_identity>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "native_pipe_handle must be a valid pipe handle", "qcore.security"));
  }

  HANDLE pipe = native_pipe_handle;
  DWORD client_pid = 0;
  if (::GetNamedPipeClientProcessId(pipe, &client_pid) == FALSE) {
    return qcore::result<pipe_client_identity>::err(win32_identity_error(
        qcore::errors::kInternal, "GetNamedPipeClientProcessId failed",
        ::GetLastError()));
  }

  HANDLE raw_self_token = nullptr;
  if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY,
                         &raw_self_token) == FALSE) {
    return qcore::result<pipe_client_identity>::err(win32_identity_error(
        qcore::errors::kInternal, "OpenProcessToken(current process) failed",
        ::GetLastError()));
  }
  unique_file_handle self_token(raw_self_token);

  std::vector<std::uint8_t> self_sid;
  if (!read_token_user_sid(self_token.native_handle(), self_sid)) {
    return qcore::result<pipe_client_identity>::err(qcore::make_error(
        qcore::errors::kInternal,
        "failed to read current process TokenUser SID", "qcore.security"));
  }

  pipe_client_identity identity{};
  identity.pid = static_cast<std::uint32_t>(client_pid);

  // SEC-07: read the client SID by impersonating the pipe client, so
  // the identity is bound to THIS pipe handle by the kernel. The old
  // OpenProcess(pid) route raced PID reuse: a client that exited
  // between GetNamedPipeClientProcessId and OpenProcess could have
  // its PID recycled by an unrelated process, whose token would then
  // be inspected instead. Each failure stage records its own reason
  // (never flattened), and decide_pipe_client still fails closed.
  if (::ImpersonateNamedPipeClient(pipe) == FALSE) {
    identity.unreadable_reason =
        token_unreadable_reason::impersonation_failed;
    identity.token_win32_error = ::GetLastError();
    return qcore::result<pipe_client_identity>::ok(identity);
  }
  struct revert_guard {
    revert_guard() = default;
    revert_guard(const revert_guard&) = delete;
    revert_guard& operator=(const revert_guard&) = delete;
    revert_guard(revert_guard&&) = delete;
    revert_guard& operator=(revert_guard&&) = delete;
    ~revert_guard() noexcept {
      if (::RevertToSelf() == FALSE) {
        std::terminate();
      }
    }
  } revert;

  HANDLE raw_client_token = nullptr;
  if (::OpenThreadToken(::GetCurrentThread(), TOKEN_QUERY, TRUE,
                        &raw_client_token) == FALSE) {
    identity.unreadable_reason = token_unreadable_reason::token_open_failed;
    identity.token_win32_error = ::GetLastError();
    return qcore::result<pipe_client_identity>::ok(identity);
  }
  unique_file_handle client_token(raw_client_token);

  std::vector<std::uint8_t> client_sid;
  if (!read_token_user_sid(client_token.native_handle(), client_sid)) {
    identity.unreadable_reason = token_unreadable_reason::sid_read_failed;
    identity.token_win32_error = ::GetLastError();
    return qcore::result<pipe_client_identity>::ok(identity);
  }

  // Re-read the client PID while still impersonating: if the pipe's
  // client changed under inspection, the SID just read cannot be
  // trusted to belong to the PID decide_pipe_client will check.
  DWORD client_pid_after = 0;
  const BOOL pid_ok = ::GetNamedPipeClientProcessId(pipe, &client_pid_after);
  if (pid_ok == FALSE || client_pid_after != client_pid) {
    identity.unreadable_reason = token_unreadable_reason::pid_changed;
    identity.token_win32_error = pid_ok == FALSE ? ::GetLastError() : 0U;
    return qcore::result<pipe_client_identity>::ok(identity);
  }

  identity.token_readable = true;
  identity.sid_matches_current_user =
      (::EqualSid(client_sid.data(), self_sid.data()) != FALSE);
  return qcore::result<pipe_client_identity>::ok(identity);
}

}  // namespace qcore::security
