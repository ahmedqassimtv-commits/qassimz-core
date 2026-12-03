// Windows implementation of qcore::security::inspect_pipe_client
// (Phase 05 PR 1, Instinct amendment 6).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstddef>
#include <cstdint>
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

  // Failure to open the client process or its token is a valid observation
  // (e.g. client exited or runs at higher privilege) reported as
  // token_readable=false so decide_pipe_client rejects fail-closed.
  HANDLE raw_client_proc =
      ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, client_pid);
  if (raw_client_proc == nullptr) {
    return qcore::result<pipe_client_identity>::ok(identity);
  }
  unique_file_handle client_proc(raw_client_proc);

  HANDLE raw_client_token = nullptr;
  if (::OpenProcessToken(client_proc.native_handle(), TOKEN_QUERY,
                         &raw_client_token) == FALSE) {
    return qcore::result<pipe_client_identity>::ok(identity);
  }
  unique_file_handle client_token(raw_client_token);

  std::vector<std::uint8_t> client_sid;
  if (!read_token_user_sid(client_token.native_handle(), client_sid)) {
    return qcore::result<pipe_client_identity>::ok(identity);
  }

  identity.token_readable = true;
  identity.sid_matches_current_user =
      (::EqualSid(client_sid.data(), self_sid.data()) != FALSE);
  return qcore::result<pipe_client_identity>::ok(identity);
}

}  // namespace qcore::security
