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
#include "qcore/security/secret_buffer.hpp"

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

// D-17: bounded reap for a cancelled overlapped operation. Waits
// up to kReapTimeoutMs for the completion event; on expiry it
// forces completion by disconnecting the instance (server) or
// closing the handle (client) and then reaps — the operation is
// guaranteed complete once the instance is disconnected/closed,
// so the OVERLAPPED and buffers are still never touched by a late
// completion, but no wait is unbounded any more. Returns false on
// expiry (the caller treats the connection as broken either way).
constexpr DWORD kReapTimeoutMs = 5000;

bool reap_cancelled(HANDLE pipe, OVERLAPPED& ov, bool is_server) {
  const DWORD waited = ::WaitForSingleObject(ov.hEvent, kReapTimeoutMs);
  bool within_deadline = waited == WAIT_OBJECT_0;
  if (!within_deadline) {
    if (is_server) {
      ::DisconnectNamedPipe(pipe);
    } else {
      ::CloseHandle(pipe);
    }
    static_cast<void>(::WaitForSingleObject(ov.hEvent, kReapTimeoutMs));
  }
  // Reap through GetOverlappedResult only while the handle is
  // still valid: the client expiry path above closed it, and
  // querying a closed handle is what /analyze reports as
  // C6001 on `pipe`/`*pipe` here. The server path disconnects
  // instead, so its handle stays valid for the reap.
  if (within_deadline || is_server) {
    DWORD transferred = 0;
    static_cast<void>(::GetOverlappedResult(pipe, &ov, &transferred, FALSE));
  }
  return within_deadline;
}

// Cancels a pending ConnectNamedPipe and reaps it: CancelIoEx targets
// THE SPECIFIC operation (CancelIo would cancel every I/O on the
// pipe); the event signals when the cancellation completes, and
// GetOverlappedResult reaps the operation. The caller MUST NOT return
// (or let the stack OVERLAPPED die) while the operation is still
// pending — the I/O manager would write the completion into freed
// stack. The results are intentionally ignored: the outcome is an
// error either way (timeout / wait failure). D-17: the wait is
// bounded now (reap_cancelled forces completion on expiry), so a
// wedged I/O manager cannot hang the caller forever.
void cancel_and_reap_connect(HANDLE pipe, OVERLAPPED& ov, bool is_server) {
  static_cast<void>(::CancelIoEx(pipe, &ov));
  static_cast<void>(reap_cancelled(pipe, ov, is_server));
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
  // F-10 test seam state (see fail_writes_for_test in transport.hpp):
  // when set, start_write fails as a broken pipe without touching
  // WriteFile, after issue_write already drained the channel queue.
  bool fail_writes_for_test = false;
  bool connected = false;
  bool closed = false;
  std::uint32_t peer_pid = 0;

  qcore::result<void> connect_server();
  qcore::result<void> connect_client();
  qcore::result<void> issue_read();
  qcore::result<void> issue_write();
  qcore::result<void> start_write();
  qcore::result<void> complete_read(DWORD bytes);
  qcore::result<void> complete_write(DWORD bytes);
  // F-10: reports the undelivered remainder of write_buffer to the
  // channel's dropped-outbound accounting, then clears it. Called
  // on every path that abandons drained bytes (pipe teardown,
  // superseding drain); a no-op when nothing remains.
  void drop_write_buffer(const char* why) noexcept;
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
  constexpr std::string_view kLocalPipePrefix = R"(\\.\pipe\)";
  if (options.pipe_name.size() <= kLocalPipePrefix.size() ||
      std::string_view(options.pipe_name).substr(0, kLocalPipePrefix.size()) !=
          kLocalPipePrefix ||
      options.pipe_name.find('\\', kLocalPipePrefix.size()) !=
          std::string::npos ||
      options.pipe_name.find('/') != std::string::npos ||
      options.pipe_name.find('\0') != std::string::npos) {
    return qcore::result<std::unique_ptr<named_pipe_transport>>::err(
        ipc_error(qcore::errors::kInvalidArgument,
                  "pipe_name must be a local \\\\.\\pipe\\<name> path"));
  }
  if (options.connect_timeout.count() < 0 || options.pump_timeout.count() < 0) {
    return qcore::result<std::unique_ptr<named_pipe_transport>>::err(
        ipc_error(qcore::errors::kInvalidArgument,
                  "timeouts must be >= 0"));
  }
  // D-11: PID 0 is not a pin. An expected PID of 0 would accept
  // any peer (decide_pipe_client used to skip the check on 0), so
  // it is rejected here exactly like a missing pin is rejected at
  // connect(). nullopt keeps its meaning: "not bound yet".
  if (options.expected_peer_pid.has_value() &&
      options.expected_peer_pid.value() == 0) {
    return qcore::result<std::unique_ptr<named_pipe_transport>>::err(
        ipc_error(qcore::errors::kInvalidArgument,
                  "expected_peer_pid must not be 0"));
  }
  if (options.expected_host_pid.has_value() &&
      options.expected_host_pid.value() == 0) {
    return qcore::result<std::unique_ptr<named_pipe_transport>>::err(
        ipc_error(qcore::errors::kInvalidArgument,
                  "expected_host_pid must not be 0"));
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

named_pipe_transport::~named_pipe_transport() {
  // D-14: the destructor fires NO channel callbacks (the channel
  // contract: pending requests are dropped silently unless close()
  // was called first). Handles are released only.
  impl_->release_handles();
}

qcore::result<void> named_pipe_transport::connect() {
  if (impl_->closed || impl_->read_event == nullptr ||
      impl_->write_event == nullptr || impl_->connect_event == nullptr) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument, "transport is closed"));
  }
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
    if (!impl_->options.expected_peer_pid.has_value() ||
        impl_->options.expected_peer_pid.value() == 0) {
      return qcore::result<void>::err(ipc_error(
          qcore::errors::kInvalidArgument,
          "expected_peer_pid must be set (non-zero) before connect()"));
    }
    return impl_->connect_server();
  }
  if (!impl_->options.expected_host_pid.has_value() ||
      impl_->options.expected_host_pid.value() == 0) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument,
        "expected_host_pid must be set (non-zero) before connect()"));
  }
  return impl_->connect_client();
}

qcore::result<void> named_pipe_transport::set_expected_peer_pid(
    std::uint32_t pid) {
  if (pid == 0) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument,
        "expected_peer_pid must not be 0"));
  }
  impl_->options.expected_peer_pid = pid;
  return qcore::result<void>::ok();
}

qcore::result<void> named_pipe_transport::set_expected_host_pid(
    std::uint32_t pid) {
  if (pid == 0) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument,
        "expected_host_pid must not be 0"));
  }
  impl_->options.expected_host_pid = pid;
  return qcore::result<void>::ok();
}

qcore::result<void> named_pipe_transport::impl::connect_server() {
  if (pipe == INVALID_HANDLE_VALUE) {
    detail::user_only_security security;
    auto security_ok = detail::build_user_only_security(
        security, impl_->options.app_container_sid);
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
        cancel_and_reap_connect(pipe, ov, options.is_server);
        // D-13: every non-success exit disconnects the instance, so
        // it cannot linger in a disconnecting state that makes
        // every later connect() fail.
        disconnect_pipe();
        return qcore::result<void>::err(ipc_error(
            errors::kIpcTimeout, "timed out waiting for a client"));
      }
      if (waited != WAIT_OBJECT_0) {
        // Capture the wait failure first: the reap below overwrites
        // the thread's last-error value.
        const DWORD wait_error = ::GetLastError();
        // Same lifetime rule as above: reap before returning.
        cancel_and_reap_connect(pipe, ov, options.is_server);
        disconnect_pipe();
        return qcore::result<void>::err(
            transport_error("waiting for a client failed", wait_error));
      }
      DWORD transferred = 0;
      if (::GetOverlappedResult(pipe, &ov, &transferred, FALSE) == FALSE) {
        const DWORD connect_error = ::GetLastError();
        disconnect_pipe();
        return qcore::result<void>::err(
            transport_error("client connect failed", connect_error));
      }
    } else {
      // Includes ERROR_NO_DATA (a client that connected and closed
      // before the server accepted): disconnect so the single
      // instance is reusable by the next connect().
      disconnect_pipe();
      return qcore::result<void>::err(
          transport_error("ConnectNamedPipe failed", error));
    }
  }
  // Verify client PID, readable token, and current-user SID equality
  // (Phase 05 PR 1, defense in depth alongside the current-user-only pipe
  // DACL).
  const auto identity_result = qcore::security::inspect_pipe_client(pipe);
  if (!identity_result.has_value()) {
    // IPC-14: identity-inspection failures are logged like
    // identity rejections (previously only the rejection path
    // logged, so an inspection failure left no trace).
    const std::string err_text = identity_result.error().to_string();
    detail::log_best_effort_noexcept([this, &err_text] {
      if (logger != nullptr) {
        logger->error("ipc: client identity inspection failed", kLogSource,
                      {{"reason", err_text}});
      }
    });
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
  if (im.connected) {
    const channel_state state = im.channel->state();
    if (state == channel_state::closed) {
      im.on_pipe_broken();
      return qcore::result<void>::err(
          ipc_error(errors::kIpcNotConnected, "channel is closed"));
    }
    if (state == channel_state::reconnecting ||
        state == channel_state::disconnected) {
      // D-03: the transport is the single owner of connection
      // state. The channel declared this connection dead on its
      // own (heartbeat miss -> reconnecting), so drop the pipe
      // and the pending read here. Do NOT call on_pipe_broken():
      // that notifies the channel again, and enter_reconnecting()
      // resets reconnect_due_ and restarts the backoff, delaying
      // the reconnect the channel already scheduled.
      // connecting/handshaking are deliberately absent from this
      // set: the pipe is legitimately open while the handshake is
      // in flight.
      im.disconnect_pipe();
      return qcore::result<void>::ok();
    }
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
      const DWORD error = ::GetLastError();
      // Tear the pipe down instead of returning with the connection
      // still marked live: otherwise every subsequent pump() retries
      // the same failing wait immediately and the caller spins at
      // full CPU. on_pipe_broken() disconnects and transitions the
      // channel out of the connected state.
      im.on_pipe_broken();
      return qcore::result<void>::err(
          transport_error("WaitForMultipleObjects failed", error));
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
    } else {
      const DWORD error = ::GetLastError();
      if (error != ERROR_IO_INCOMPLETE) {
        im.on_pipe_broken();
        return qcore::result<void>::err(ipc_error(
            errors::kIpcNotConnected,
            "pipe read failed (win32=" + std::to_string(error) + ")"));
      }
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
    } else {
      const DWORD error = ::GetLastError();
      if (error != ERROR_IO_INCOMPLETE) {
        im.on_pipe_broken();
        return qcore::result<void>::err(ipc_error(
            errors::kIpcNotConnected,
            "pipe write failed (win32=" + std::to_string(error) + ")"));
      }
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
  // Every other read error also tears the pipe down (D-03): an
  // unmapped I/O error must not leave the transport reporting
  // connected while every pump repeats the same failure.
  on_pipe_broken();
  return qcore::result<void>::err(
      transport_error("pipe read failed", error));
}

qcore::result<void> named_pipe_transport::impl::start_write() {
  if (fail_writes_for_test) {
    // F-10 seam: the drained bytes in write_buffer are lost exactly
    // as on a real broken-pipe write failure.
    on_pipe_broken();
    return qcore::result<void>::err(ipc_error(
        errors::kIpcNotConnected, "pipe write failed: peer is gone"));
  }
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
  // Every other write error also tears the pipe down (D-03), for
  // the same single-owner reason as issue_read.
  on_pipe_broken();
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
  if (!write_buffer.empty()) {
    qcore::security::secure_zero(write_buffer.data(), write_buffer.size());
  }
  write_buffer.clear();
  write_offset = 0;
  return qcore::result<void>::ok();
}

qcore::result<void> named_pipe_transport::impl::issue_write() {
  // F-10: never overwrite an undelivered remainder silently. The
  // buffer is normally empty here (cleared on completion and on
  // teardown); if a remainder somehow survives, account it first.
  drop_write_buffer("superseded by new drain");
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
    // D-17: the reap waits are bounded. Each waits up to
    // kReapTimeoutMs for its completion event; on expiry the
    // DisconnectNamedPipe/CloseHandle below forces completion, and
    // the GetOverlappedResult(FALSE) calls after it reap the forced
    // completions before any buffer is cleared — so no completion
    // can race into freed memory, and no wait is unbounded.
    bool read_reaped = !read_pending;
    bool write_reaped = !write_pending;
    if (read_pending) {
      read_reaped =
          ::WaitForSingleObject(read_event, kReapTimeoutMs) == WAIT_OBJECT_0;
      if (read_reaped) {
        DWORD bytes = 0;
        static_cast<void>(::GetOverlappedResult(pipe, &read_ov, &bytes, FALSE));
      }
    }
    if (write_pending) {
      write_reaped =
          ::WaitForSingleObject(write_event, kReapTimeoutMs) == WAIT_OBJECT_0;
      if (write_reaped) {
        DWORD bytes = 0;
        if (::GetOverlappedResult(pipe, &write_ov, &bytes, FALSE) == TRUE) {
          // F-10: bytes the reap confirms written are delivered;
          // only the remainder counts as dropped below.
          const std::size_t remaining = write_buffer.size() - write_offset;
          write_offset +=
              std::min<std::size_t>(static_cast<std::size_t>(bytes), remaining);
        }
      }
    }
    if (options.is_server) {
      // The instance stays for the next connect().
      ::DisconnectNamedPipe(pipe);
    } else {
      ::CloseHandle(pipe);
      pipe = INVALID_HANDLE_VALUE;
    }
    // Forced completions (deadline expiry above) are reaped now
    // that the instance is disconnected / the handle is closed;
    // only query GetOverlappedResult while the pipe handle is still valid.
    if (!read_reaped && pipe != INVALID_HANDLE_VALUE) {
      DWORD bytes = 0;
      static_cast<void>(::GetOverlappedResult(pipe, &read_ov, &bytes, FALSE));
    }
    if (!write_reaped && pipe != INVALID_HANDLE_VALUE) {
      DWORD bytes = 0;
      if (::GetOverlappedResult(pipe, &write_ov, &bytes, FALSE) == TRUE) {
        const std::size_t remaining = write_buffer.size() - write_offset;
        write_offset +=
            std::min<std::size_t>(static_cast<std::size_t>(bytes), remaining);
      }
    }
  }
  connected = false;
  peer_pid = 0;
  read_pending = false;
  write_pending = false;
  // F-10: any drained-but-undelivered remainder is reported to the
  // channel before the buffer goes away.
  drop_write_buffer("pipe disconnected");
}

void named_pipe_transport::impl::drop_write_buffer(const char* why) noexcept {
  const std::size_t remaining = write_buffer.size() - write_offset;
  if (remaining > 0) {
    channel->account_dropped_outbound(remaining, why);
  }
  if (!write_buffer.empty()) {
    qcore::security::secure_zero(write_buffer.data(), write_buffer.size());
  }
  write_buffer.clear();
  write_offset = 0;
}

void named_pipe_transport::impl::on_pipe_broken() noexcept {
  // D-14: notify only on a real connected-to-disconnected
  // transition. A repeat call on an already-disconnected
  // transport must not re-enter the channel's reconnecting state
  // or reset its backoff — that is what makes disconnect()/close()
  // idempotent.
  const bool was_connected = connected;
  disconnect_pipe();
  if (!was_connected) {
    return;
  }
  detail::log_best_effort_noexcept([this] {
    if (logger != nullptr) {
      logger->warning("ipc: pipe disconnected", kLogSource);
    }
  });
  channel->on_transport_disconnected();
}

void named_pipe_transport::impl::release_handles() noexcept {
  closed = true;
  disconnect_pipe();
  if (pipe != INVALID_HANDLE_VALUE) {
    ::CloseHandle(pipe);
    pipe = INVALID_HANDLE_VALUE;
  }
  if (read_event != nullptr) {
    ::CloseHandle(read_event);
    read_event = nullptr;
  }
  read_ov.hEvent = nullptr;
  if (write_event != nullptr) {
    ::CloseHandle(write_event);
    write_event = nullptr;
  }
  write_ov.hEvent = nullptr;
  if (connect_event != nullptr) {
    ::CloseHandle(connect_event);
    connect_event = nullptr;
  }
}

void named_pipe_transport::disconnect() noexcept {
  impl_->on_pipe_broken();
}

void fail_writes_for_test(named_pipe_transport& transport) noexcept {
  transport.impl_->fail_writes_for_test = true;
}

void named_pipe_transport::close() noexcept {
  // D-14: complete pending callbacks through the channel's own
  // close path (exactly-once failure delivery, idempotent),
  // instead of firing on_transport_disconnected from teardown.
  // The pipe is dropped first so no completion can race the
  // channel close.
  impl_->disconnect_pipe();
  impl_->channel->close();
  impl_->release_handles();
}

bool named_pipe_transport::is_connected() const noexcept {
  return impl_->connected;
}

bool named_pipe_transport::has_pending_write() const noexcept {
  return impl_->write_pending ||
         impl_->write_offset < impl_->write_buffer.size();
}

std::uint32_t named_pipe_transport::peer_pid() const noexcept {
  return impl_->peer_pid;
}

}  // namespace qcore::ipc
