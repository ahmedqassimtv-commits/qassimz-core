// qcore::ipc named-pipe transport implementation (Phase 4, Step 2).
// Windows only: CreateNamedPipeW / CreateFileW with overlapped I/O,
// a current-user-only DACL, and PID validation on both ends.
//
// Hardening (owner order): FILE_FLAG_FIRST_PIPE_INSTANCE +
// PIPE_REJECT_REMOTE_CLIENTS on the server (no pipe squatting, no
// network clients); the pipe DACL grants access to the current user
// SID only (everyone else is denied by the absence of an ACE); the
// server validates the client PID via GetNamedPipeClientProcessId
// against the worker it launched, and the client validates the server
// PID via GetNamedPipeServerProcessId against the host that launched
// it. The session token never appears here: it travels out-of-band
// (worker environment variable, see process.hpp / the demo worker).
//
// Single-threaded pump model: pump() drives channel.tick() every
// round and performs one overlapped I/O round; all channel interaction
// happens on the pump thread, so no locks are needed.
#include "qcore/ipc/transport.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <windows.h>

#include <Aclapi.h>
#include <bcrypt.h>

#include "detail/ipc_log.hpp"
#include "detail/win32_util.hpp"
#include "qcore/error.hpp"
#include "qcore/security/ipc_identity.hpp"

namespace qcore::ipc {
namespace {

constexpr const char* kLogSource = "qcore.ipc";
constexpr DWORD kPipeInBufferBytes = 65536;
constexpr DWORD kPipeOutBufferBytes = 65536;

qcore::error ipc_error(int code, const std::string& message) {
  return qcore::make_error(code, message, "qcore.ipc");
}

qcore::error transport_error(const std::string& what, DWORD code) {
  return qcore::make_error(errors::kIpcTransportError,
                           what + " (win32=" + std::to_string(code) + ")",
                           "qcore.ipc");
}

// Cancels a pending ConnectNamedPipe and reaps it: CancelIoEx targets
// THE SPECIFIC operation (CancelIo would cancel every I/O on the
// pipe); the event signals when the cancellation completes, and
// GetOverlappedResult reaps the operation. The caller MUST NOT return
// (or let the stack OVERLAPPED die) while the operation is still
// pending — the I/O manager would write the completion into freed
// stack. The results are intentionally ignored: the outcome is an
// error either way (timeout / wait failure). The wait is INFINITE by
// design: returning early would reintroduce the exact bug this
// helper exists to prevent.
void cancel_and_reap_connect(HANDLE pipe, OVERLAPPED& ov) {
  static_cast<void>(::CancelIoEx(pipe, &ov));
  static_cast<void>(::WaitForSingleObject(ov.hEvent, INFINITE));
  DWORD transferred = 0;
  static_cast<void>(::GetOverlappedResult(pipe, &ov, &transferred, FALSE));
}

// RAII HANDLE (nullptr / INVALID_HANDLE_VALUE both mean "none").
struct handle_guard {
  HANDLE handle = nullptr;
  handle_guard() = default;
  explicit handle_guard(HANDLE value) : handle(value) {}
  ~handle_guard() { reset(); }
  handle_guard(const handle_guard&) = delete;
  handle_guard& operator=(const handle_guard&) = delete;
  handle_guard(handle_guard&&) = delete;
  handle_guard& operator=(handle_guard&&) = delete;
  void reset(HANDLE value = nullptr) {
    if (handle != nullptr && handle != INVALID_HANDLE_VALUE) {
      ::CloseHandle(handle);
    }
    handle = value;
  }
  HANDLE get() const noexcept { return handle; }
};

// Owns a SECURITY_ATTRIBUTES whose DACL grants access to the current
// user SID only. The descriptor is valid only while this object lives;
// it is used for the CreateNamedPipeW call and then discarded (the
// pipe copies the DACL at creation).
struct user_only_security {
  handle_guard token;
  std::vector<std::uint8_t> sid_storage;
  PACL acl = nullptr;
  SECURITY_DESCRIPTOR descriptor{};
  SECURITY_ATTRIBUTES attributes{};
  user_only_security() {
    attributes.nLength = sizeof(attributes);
    attributes.lpSecurityDescriptor = &descriptor;
    attributes.bInheritHandle = FALSE;
  }
  ~user_only_security() {
    if (acl != nullptr) {
      ::LocalFree(acl);
      acl = nullptr;
    }
  }
  user_only_security(const user_only_security&) = delete;
  user_only_security& operator=(const user_only_security&) = delete;
  user_only_security(user_only_security&&) = delete;
  user_only_security& operator=(user_only_security&&) = delete;
};

qcore::result<void> build_user_only_security(user_only_security& out) {
  HANDLE raw_token = nullptr;
  if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &raw_token) ==
      FALSE) {
    return qcore::result<void>::err(
        transport_error("OpenProcessToken failed", ::GetLastError()));
  }
  out.token.reset(raw_token);
  DWORD size = 0;
  ::GetTokenInformation(out.token.get(), TokenUser, nullptr, 0, &size);
  if (::GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
    return qcore::result<void>::err(transport_error(
        "GetTokenInformation size query failed", ::GetLastError()));
  }
  std::vector<std::uint8_t> buffer(size);
  if (::GetTokenInformation(out.token.get(), TokenUser, buffer.data(), size,
                            &size) == FALSE) {
    return qcore::result<void>::err(
        transport_error("GetTokenInformation failed", ::GetLastError()));
  }
  const TOKEN_USER* user =
      reinterpret_cast<const TOKEN_USER*>(buffer.data());
  const DWORD sid_length = ::GetLengthSid(user->User.Sid);
  out.sid_storage.resize(sid_length);
  if (::CopySid(sid_length, out.sid_storage.data(), user->User.Sid) ==
      FALSE) {
    return qcore::result<void>::err(
        transport_error("CopySid failed", ::GetLastError()));
  }
  EXPLICIT_ACCESSW access{};
  access.grfAccessPermissions = GENERIC_ALL;
  access.grfAccessMode = SET_ACCESS;
  access.grfInheritance = NO_INHERITANCE;
  access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
  access.Trustee.TrusteeType = TRUSTEE_IS_USER;
  access.Trustee.ptstrName =
      reinterpret_cast<LPWSTR>(out.sid_storage.data());
  PACL acl = nullptr;
  const DWORD acl_result = ::SetEntriesInAclW(1, &access, nullptr, &acl);
  if (acl_result != ERROR_SUCCESS) {
    return qcore::result<void>::err(
        transport_error("SetEntriesInAcl failed", acl_result));
  }
  out.acl = acl;
  if (::InitializeSecurityDescriptor(&out.descriptor,
                                     SECURITY_DESCRIPTOR_REVISION) == FALSE) {
    return qcore::result<void>::err(transport_error(
        "InitializeSecurityDescriptor failed", ::GetLastError()));
  }
  if (::SetSecurityDescriptorDacl(&out.descriptor, TRUE, out.acl, FALSE) ==
      FALSE) {
    return qcore::result<void>::err(transport_error(
        "SetSecurityDescriptorDacl failed", ::GetLastError()));
  }
  return qcore::result<void>::ok();
}

}  // namespace

qcore::result<session_token> cng_token_source::next_token() {
  session_token token{};
  const NTSTATUS status =
      ::BCryptGenRandom(nullptr, token.data(),
                        static_cast<ULONG>(token.size()),
                        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
  if (!BCRYPT_SUCCESS(status)) {
    return qcore::result<session_token>::err(
        ipc_error(errors::kIpcTransportError, "BCryptGenRandom failed"));
  }
  return qcore::result<session_token>::ok(token);
}

struct named_pipe_transport::impl {
  pipe_transport_options options;
  channel* channel = nullptr;
  qcore::logging::logger* logger = nullptr;

  HANDLE pipe = INVALID_HANDLE_VALUE;
  HANDLE read_event = nullptr;
  HANDLE write_event = nullptr;
  HANDLE connect_event = nullptr;
  OVERLAPPED read_ov{};
  OVERLAPPED write_ov{};
  bool read_pending = false;
  bool write_pending = false;
  std::vector<std::uint8_t> read_buffer;
  std::vector<std::uint8_t> write_buffer;
  std::size_t write_offset = 0;
  bool connected = false;
  std::uint32_t peer_pid = 0;

  qcore::result<void> connect_server();
  qcore::result<void> connect_client();
  qcore::result<void> issue_read();
  qcore::result<void> issue_write();
  qcore::result<void> start_write();
  qcore::result<void> complete_read(DWORD bytes);
  qcore::result<void> complete_write(DWORD bytes);
  void disconnect_pipe() noexcept;
  void on_pipe_broken() noexcept;
  void release_handles() noexcept;
};

qcore::result<std::unique_ptr<named_pipe_transport>>
named_pipe_transport::create(pipe_transport_options options, channel* channel,
                             qcore::logging::logger* logger) {
  if (channel == nullptr) {
    return qcore::result<std::unique_ptr<named_pipe_transport>>::err(
        ipc_error(qcore::errors::kInvalidArgument, "channel must not be null"));
  }
  if (options.pipe_name.empty()) {
    return qcore::result<std::unique_ptr<named_pipe_transport>>::err(
        ipc_error(qcore::errors::kInvalidArgument,
                  "pipe_name must not be empty"));
  }
  if (options.connect_timeout.count() < 0 || options.pump_timeout.count() < 0) {
    return qcore::result<std::unique_ptr<named_pipe_transport>>::err(
        ipc_error(qcore::errors::kInvalidArgument,
                  "timeouts must be >= 0"));
  }
  auto transport =
      std::unique_ptr<named_pipe_transport>(new named_pipe_transport());
  transport->impl_ = std::make_unique<impl>();
  transport->impl_->options = std::move(options);
  transport->impl_->channel = channel;
  transport->impl_->logger = logger;
  transport->impl_->read_buffer.resize(kPipeInBufferBytes);
  transport->impl_->read_event =
      ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  transport->impl_->write_event =
      ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  transport->impl_->connect_event =
      ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (transport->impl_->read_event == nullptr ||
      transport->impl_->write_event == nullptr ||
      transport->impl_->connect_event == nullptr) {
    const DWORD error = ::GetLastError();
    transport->impl_->release_handles();
    return qcore::result<std::unique_ptr<named_pipe_transport>>::err(
        transport_error("CreateEvent failed", error));
  }
  transport->impl_->read_ov.hEvent = transport->impl_->read_event;
  transport->impl_->write_ov.hEvent = transport->impl_->write_event;
  return qcore::result<std::unique_ptr<named_pipe_transport>>::ok(
      std::move(transport));
}

named_pipe_transport::~named_pipe_transport() { close(); }

qcore::result<void> named_pipe_transport::connect() {
  if (impl_->connected) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument, "transport already connected"));
  }
  // Mandatory PID check (Step 2 fix batch): a missing PID means
  // "accept any peer", which silently defeats the pipe-squatting
  // defense — fail closed BEFORE touching the pipe. kInvalidArgument
  // because no peer was contacted: the configuration itself is
  // invalid. Server side requires expected_peer_pid, client side
  // requires expected_host_pid. Bind (or re-bind, e.g. after a
  // worker relaunch) with set_expected_peer_pid() /
  // set_expected_host_pid().
  if (impl_->options.is_server) {
    if (!impl_->options.expected_peer_pid.has_value()) {
      return qcore::result<void>::err(ipc_error(
          qcore::errors::kInvalidArgument,
          "expected_peer_pid must be set before connect()"));
    }
    return impl_->connect_server();
  }
  if (!impl_->options.expected_host_pid.has_value()) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument,
        "expected_host_pid must be set before connect()"));
  }
  return impl_->connect_client();
}

void named_pipe_transport::set_expected_peer_pid(std::uint32_t pid) noexcept {
  impl_->options.expected_peer_pid = pid;
}

void named_pipe_transport::set_expected_host_pid(std::uint32_t pid) noexcept {
  impl_->options.expected_host_pid = pid;
}

qcore::result<void> named_pipe_transport::impl::connect_server() {
  if (pipe == INVALID_HANDLE_VALUE) {
    user_only_security security;
    auto security_ok = build_user_only_security(security);
    if (!security_ok.has_value()) {
      return security_ok;
    }
    auto name = detail::utf8_to_wide(options.pipe_name);
    if (!name.has_value()) {
      return qcore::result<void>::err(name.error());
    }
    pipe = ::CreateNamedPipeW(
        name.value().c_str(),
        PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
            FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT |
            PIPE_REJECT_REMOTE_CLIENTS,
        1, kPipeInBufferBytes, kPipeOutBufferBytes, 0,
        &security.attributes);
    if (pipe == INVALID_HANDLE_VALUE) {
      return qcore::result<void>::err(
          transport_error("CreateNamedPipe failed", ::GetLastError()));
    }
  }
  ::ResetEvent(connect_event);
  OVERLAPPED ov{};
  ov.hEvent = connect_event;
  const BOOL accepted = ::ConnectNamedPipe(pipe, &ov);
  if (accepted == FALSE) {
    const DWORD error = ::GetLastError();
    if (error == ERROR_PIPE_CONNECTED) {
      // A client connected between CreateNamedPipe and ConnectNamedPipe.
    } else if (error == ERROR_IO_PENDING) {
      const DWORD waited = ::WaitForSingleObject(
          connect_event, detail::to_wait_ms(options.connect_timeout));
      if (waited == WAIT_TIMEOUT) {
        // Cancel THE SPECIFIC operation and reap it before returning:
        // the OVERLAPPED `ov` lives on this stack frame, so it must
        // not die while the operation is still pending. (The old code
        // called CancelIo() and returned at once — the pending
        // ConnectNamedPipe could then complete into freed stack.)
        cancel_and_reap_connect(pipe, ov);
        return qcore::result<void>::err(ipc_error(
            errors::kIpcTimeout, "timed out waiting for a client"));
      }
      if (waited != WAIT_OBJECT_0) {
        // Capture the wait failure first: the reap below overwrites
        // the thread's last-error value.
        const DWORD wait_error = ::GetLastError();
        // Same lifetime rule as above: reap before returning.
        cancel_and_reap_connect(pipe, ov);
        return qcore::result<void>::err(
            transport_error("waiting for a client failed", wait_error));
      }
      DWORD transferred = 0;
      if (::GetOverlappedResult(pipe, &ov, &transferred, FALSE) == FALSE) {
        return qcore::result<void>::err(transport_error(
            "client connect failed", ::GetLastError()));
      }
    } else {
      return qcore::result<void>::err(
          transport_error("ConnectNamedPipe failed", error));
    }
  }
  // Verify client PID, readable token, and current-user SID equality
  // (Phase 05 PR 1, defense in depth alongside the current-user-only pipe
  // DACL).
  const auto identity_result = qcore::security::inspect_pipe_client(pipe);
  if (!identity_result.has_value()) {
    const std::string err_text = identity_result.error().to_string();
    disconnect_pipe();
    return qcore::result<void>::err(ipc_error(
        errors::kIpcTransportError,
        "pipe client identity inspection failed: " + err_text));
  }
  const qcore::security::pipe_client_identity& identity =
      identity_result.value();
  peer_pid = identity.pid;
  const std::uint32_t expected_pid = options.expected_peer_pid.value_or(0);
  const auto decision =
      qcore::security::decide_pipe_client(identity, expected_pid);
  if (!decision.has_value()) {
    const std::string reason = decision.error().to_string();
    disconnect_pipe();
    peer_pid = 0;
    detail::log_best_effort_noexcept([this, pid = identity.pid, &reason] {
      if (logger != nullptr) {
        logger->error("ipc: client identity rejected", kLogSource,
                      {{"pid", std::to_string(pid)}, {"reason", reason}});
      }
    });
    return qcore::result<void>::err(
        ipc_error(errors::kIpcPeerMismatch, decision.error().message));
  }
  connected = true;
  auto notified = channel->on_transport_connected();
  if (!notified.has_value()) {
    disconnect_pipe();
    connected = false;
    peer_pid = 0;
    return notified;
  }
  detail::log_best_effort_noexcept([this] {
    if (logger != nullptr) {
      logger->debug("ipc: pipe client connected", kLogSource,
                    {{"pid", std::to_string(peer_pid)}});
    }
  });
  // The first read is issued by the next pump() (it already does
  // `if (connected && !read_pending) issue_read()`), NOT here: a read
  // issued on the connecting thread is cancelled if that thread exits
  // before the pumping thread collects it (ERROR_OPERATION_ABORTED).
  return qcore::result<void>::ok();
}

qcore::result<void> named_pipe_transport::impl::connect_client() {
  auto name = detail::utf8_to_wide(options.pipe_name);
  if (!name.has_value()) {
    return qcore::result<void>::err(name.error());
  }
  // Wait for the pipe to appear and connect, in short slices, so a
  // pipe that is created a moment later is still found — and a pipe
  // that never appears fails with kIpcTimeout at the deadline, not
  // earlier. A CreateFileW that fails with ERROR_PIPE_BUSY (another
  // client grabbed the single instance — the server's PID check
  // rejects it and the instance frees up again) retries the same way
  // instead of failing at once.
  const auto deadline =
      std::chrono::steady_clock::now() + options.connect_timeout;
  std::uint32_t not_found_attempts = 0;
  while (true) {
    if (::WaitNamedPipeW(name.value().c_str(), 200) == TRUE) {
      // IPC-08: declare identification-level impersonation — the
      // server may read our identity (PID/SID checks) but can never
      // impersonate us to access resources.
      pipe = ::CreateFileW(name.value().c_str(),
                           GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                           OPEN_EXISTING, detail::client_create_file_flags(),
                           nullptr);
      if (pipe != INVALID_HANDLE_VALUE) {
        break;
      }
      const DWORD error = ::GetLastError();
      if (error != ERROR_PIPE_BUSY) {
        return qcore::result<void>::err(
            transport_error("CreateFile failed", error));
      }
      // Instance busy: loop back and wait for it to free up.
    } else {
      const DWORD error = ::GetLastError();
      if (error != ERROR_SEM_TIMEOUT && error != ERROR_FILE_NOT_FOUND) {
        return qcore::result<void>::err(
            transport_error("WaitNamedPipe failed", error));
      }
      if (error == ERROR_FILE_NOT_FOUND) {
        // IPC-04: WaitNamedPipe returns immediately for a pipe that
        // does not exist yet — without a pause this loop busy-spins
        // until the deadline. Back off briefly (bounded by the
        // remaining deadline) so a late-appearing pipe is still
        // found without burning a core.
        const auto now = std::chrono::steady_clock::now();
        if (now < deadline) {
          const auto remaining =
              std::chrono::duration_cast<std::chrono::milliseconds>(
                  deadline - now);
          const std::chrono::milliseconds backoff =
              detail::client_not_found_backoff(not_found_attempts++);
          ::Sleep(static_cast<DWORD>(std::min(backoff, remaining).count()));
        }
      }
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return qcore::result<void>::err(
          ipc_error(errors::kIpcTimeout, "timed out waiting for the pipe"));
    }
  }
  DWORD server_pid = 0;
  if (::GetNamedPipeServerProcessId(pipe, &server_pid) == FALSE) {
    const DWORD error = ::GetLastError();
    ::CloseHandle(pipe);
    pipe = INVALID_HANDLE_VALUE;
    return qcore::result<void>::err(transport_error(
        "GetNamedPipeServerProcessId failed", error));
  }
  peer_pid = server_pid;
  if (options.expected_host_pid.has_value() &&
      server_pid != options.expected_host_pid.value()) {
    ::CloseHandle(pipe);
    pipe = INVALID_HANDLE_VALUE;
    peer_pid = 0;
    return qcore::result<void>::err(ipc_error(
        errors::kIpcPeerMismatch,
        "pipe server PID does not match the host"));
  }
  connected = true;
  auto notified = channel->on_transport_connected();
  if (!notified.has_value()) {
    ::CloseHandle(pipe);
    pipe = INVALID_HANDLE_VALUE;
    connected = false;
    peer_pid = 0;
    return notified;
  }
  // The first read is issued by the next pump() (it already does
  // `if (connected && !read_pending) issue_read()`), NOT here: a read
  // issued on the connecting thread is cancelled if that thread exits
  // before the pumping thread collects it (ERROR_OPERATION_ABORTED).
  return qcore::result<void>::ok();
}

qcore::result<void> named_pipe_transport::pump() {
  impl& im = *impl_;
  im.channel->tick();
  if (!im.connected) {
    // Disconnected: tick() already drove the reconnect backoff; there
    // is no I/O to do. The app re-connects when reconnect_due().
    return qcore::result<void>::ok();
  }
  if (im.channel->state() == channel_state::closed) {
    im.on_pipe_broken();
    return qcore::result<void>::err(
        ipc_error(errors::kIpcNotConnected, "channel is closed"));
  }
  HANDLE events[2];
  int count = 0;
  if (im.read_pending) {
    events[count++] = im.read_event;
  }
  if (im.write_pending) {
    events[count++] = im.write_event;
  }
  if (count > 0) {
    const DWORD waited = ::WaitForMultipleObjects(
        static_cast<DWORD>(count), events, FALSE,
        detail::to_wait_ms(im.options.pump_timeout));
    if (waited == WAIT_FAILED) {
      return qcore::result<void>::err(transport_error(
          "WaitForMultipleObjects failed", ::GetLastError()));
    }
  }
  if (im.read_pending) {
    DWORD bytes = 0;
    const BOOL done =
        ::GetOverlappedResult(im.pipe, &im.read_ov, &bytes, FALSE);
    if (done == TRUE) {
      im.read_pending = false;
      auto completed = im.complete_read(bytes);
      if (!completed.has_value()) {
        return completed;
      }
    } else if (::GetLastError() != ERROR_IO_INCOMPLETE) {
      im.on_pipe_broken();
      return qcore::result<void>::err(
          ipc_error(errors::kIpcNotConnected, "pipe read failed"));
    }
  }
  if (im.write_pending) {
    DWORD bytes = 0;
    const BOOL done =
        ::GetOverlappedResult(im.pipe, &im.write_ov, &bytes, FALSE);
    if (done == TRUE) {
      im.write_pending = false;
      auto completed = im.complete_write(bytes);
      if (!completed.has_value()) {
        return completed;
      }
    } else if (::GetLastError() != ERROR_IO_INCOMPLETE) {
      im.on_pipe_broken();
      return qcore::result<void>::err(
          ipc_error(errors::kIpcNotConnected, "pipe write failed"));
    }
  }
  if (im.connected && !im.read_pending) {
    auto issued = im.issue_read();
    if (!issued.has_value()) {
      return issued;
    }
  }
  if (im.connected && !im.write_pending && im.channel->has_outbound()) {
    auto flushed = im.issue_write();
    if (!flushed.has_value()) {
      return flushed;
    }
  }
  return qcore::result<void>::ok();
}

qcore::result<void> named_pipe_transport::impl::issue_read() {
  ::ResetEvent(read_event);
  DWORD bytes = 0;
  const BOOL ok = ::ReadFile(pipe, read_buffer.data(), kPipeInBufferBytes,
                             &bytes, &read_ov);
  if (ok == TRUE) {
    // Completed synchronously: the event is signaled; the next pump
    // collects the count via GetOverlappedResult.
    read_pending = true;
    return qcore::result<void>::ok();
  }
  const DWORD error = ::GetLastError();
  if (error == ERROR_IO_PENDING) {
    read_pending = true;
    return qcore::result<void>::ok();
  }
  if (error == ERROR_BROKEN_PIPE || error == ERROR_NO_DATA) {
    on_pipe_broken();
    return qcore::result<void>::err(ipc_error(
        errors::kIpcNotConnected, "pipe read failed: peer is gone"));
  }
  return qcore::result<void>::err(
      transport_error("pipe read failed", error));
}

qcore::result<void> named_pipe_transport::impl::start_write() {
  ::ResetEvent(write_event);
  DWORD written = 0;
  const BOOL ok = ::WriteFile(
      pipe, write_buffer.data() + write_offset,
      static_cast<DWORD>(write_buffer.size() - write_offset), &written,
      &write_ov);
  if (ok == TRUE) {
    // Completed synchronously: the event is signaled; the next pump
    // collects the count via GetOverlappedResult.
    write_pending = true;
    return qcore::result<void>::ok();
  }
  const DWORD error = ::GetLastError();
  if (error == ERROR_IO_PENDING) {
    write_pending = true;
    return qcore::result<void>::ok();
  }
  if (error == ERROR_BROKEN_PIPE || error == ERROR_NO_DATA) {
    on_pipe_broken();
    return qcore::result<void>::err(ipc_error(
        errors::kIpcNotConnected, "pipe write failed: peer is gone"));
  }
  return qcore::result<void>::err(
      transport_error("pipe write failed", error));
}

qcore::result<void> named_pipe_transport::impl::complete_read(DWORD bytes) {
  if (bytes == 0) {
    // Graceful close by the peer (EOF on the pipe).
    on_pipe_broken();
    return qcore::result<void>::err(
        ipc_error(errors::kIpcNotConnected, "peer closed the pipe"));
  }
  auto fed = channel->on_bytes_received(
      read_buffer.data(), static_cast<std::size_t>(bytes));
  if (!fed.has_value()) {
    // The channel closed itself (structural violation): drop the pipe.
    on_pipe_broken();
    return fed;
  }
  return qcore::result<void>::ok();
}

qcore::result<void> named_pipe_transport::impl::complete_write(DWORD bytes) {
  write_offset += static_cast<std::size_t>(bytes);
  if (write_offset < write_buffer.size()) {
    // Partial write: send the rest (picked up by the next pump).
    return start_write();
  }
  write_buffer.clear();
  write_offset = 0;
  return qcore::result<void>::ok();
}

qcore::result<void> named_pipe_transport::impl::issue_write() {
  // take_outbound() drains the channel's queue into a fresh buffer;
  // the queue is bounded (limits.max_outbound_bytes), so this copy is
  // bounded too.
  write_buffer = channel->take_outbound();
  write_offset = 0;
  if (write_buffer.empty()) {
    return qcore::result<void>::ok();
  }
  return start_write();
}

void named_pipe_transport::impl::disconnect_pipe() noexcept {
  if (pipe != INVALID_HANDLE_VALUE) {
    ::CancelIoEx(pipe, nullptr);
    // IPC-02: reap every cancelled operation BEFORE the OVERLAPPED
    // structs, the buffers, or the handle are reused or freed.
    // CancelIoEx only requests cancellation — the I/O manager still
    // writes the completion into the OVERLAPPED (and may touch the
    // read/write buffers) until the operation actually completes.
    // GetOverlappedResult with bWait=TRUE blocks until that happens,
    // so the DisconnectNamedPipe/CloseHandle and the buffer clears
    // below can never race a late completion into freed memory.
    if (read_pending) {
      DWORD bytes = 0;
      static_cast<void>(::GetOverlappedResult(pipe, &read_ov, &bytes, TRUE));
    }
    if (write_pending) {
      DWORD bytes = 0;
      static_cast<void>(
          ::GetOverlappedResult(pipe, &write_ov, &bytes, TRUE));
    }
    if (options.is_server) {
      // The instance stays for the next connect().
      ::DisconnectNamedPipe(pipe);
    } else {
      ::CloseHandle(pipe);
      pipe = INVALID_HANDLE_VALUE;
    }
  }
  connected = false;
  peer_pid = 0;
  read_pending = false;
  write_pending = false;
  write_buffer.clear();
  write_offset = 0;
}

void named_pipe_transport::impl::on_pipe_broken() noexcept {
  disconnect_pipe();
  detail::log_best_effort_noexcept([this] {
    if (logger != nullptr) {
      logger->warning("ipc: pipe disconnected", kLogSource);
    }
  });
  channel->on_transport_disconnected();
}

void named_pipe_transport::impl::release_handles() noexcept {
  disconnect_pipe();
  if (pipe != INVALID_HANDLE_VALUE) {
    ::CloseHandle(pipe);
    pipe = INVALID_HANDLE_VALUE;
  }
  if (read_event != nullptr) {
    ::CloseHandle(read_event);
    read_event = nullptr;
  }
  if (write_event != nullptr) {
    ::CloseHandle(write_event);
    write_event = nullptr;
  }
  if (connect_event != nullptr) {
    ::CloseHandle(connect_event);
    connect_event = nullptr;
  }
}

void named_pipe_transport::disconnect() noexcept {
  impl_->on_pipe_broken();
}

void named_pipe_transport::close() noexcept {
  impl_->on_pipe_broken();
  impl_->release_handles();
}

bool named_pipe_transport::is_connected() const noexcept {
  return impl_->connected;
}

std::uint32_t named_pipe_transport::peer_pid() const noexcept {
  return impl_->peer_pid;
}

}  // namespace qcore::ipc
