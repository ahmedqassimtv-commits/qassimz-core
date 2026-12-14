// qcore::ipc named-pipe transport + CNG token source (Phase 4, Step 2).
//
// Public header is PURE C++20: no <windows.h> anywhere here. The
// implementation lives in src/transport_win32.cpp (Windows only) and
// the class is a pimpl: on non-Windows platforms the implementation
// TU is not built and nothing may construct or use the transport.
//
// The transport owns the OS pipe only — it does NOT own the channel:
// it drives a non-owning channel* (handshake, byte pump, tick,
// disconnect notifications). Destroy the transport BEFORE the channel
// (the test harness and the demo worker both declare the channel
// first, so reverse destruction order does that).
//
// Threading contract (Step 2 fix batch): the transport is NOT
// thread-safe. ONE thread — the pump thread — owns every call into
// the transport and its channel: create/connect/pump/disconnect/
// close, the PID setters below, and destruction. NO transport or
// channel call is safe from any other thread. pump() drives
// channel.tick() every round, so timeouts, heartbeats and reconnect
// backoff all run off the same loop. Destruction order: destroy the
// transport BEFORE the channel (the transport drives a non-owning
// channel*).
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "qcore/error.hpp"
#include "qcore/ipc/auth.hpp"
#include "qcore/ipc/channel.hpp"
#include "qcore/logging.hpp"
#include "qcore/result.hpp"

namespace qcore::ipc {

// Production token source: 32 random bytes from BCryptGenRandom (CNG,
// BCRYPT_USE_SYSTEM_PREFERRED_RNG). Windows only — implemented in
// src/transport_win32.cpp. A fresh token is generated on every call;
// the channel caches the first one for the whole session.
class cng_token_source : public token_source {
 public:
  qcore::result<session_token> next_token() override;
};

struct pipe_transport_options {
  // Full pipe name, e.g. "\\\\.\\pipe\\qassimz-ipc-<session>". The
  // caller owns uniqueness (tests use pid + counter; the host uses a
  // per-session random suffix). ASCII in practice; UTF-8 accepted.
  std::string pipe_name;
  // Server (host): creates the pipe and waits for a client. Client
  // (worker): connects to an existing pipe.
  bool is_server = true;
  // How long connect() waits: for the server, for a client to arrive;
  // for the client, for the pipe to appear (WaitNamedPipeW).
  std::chrono::milliseconds connect_timeout{5000};
  // How long one pump() round waits for I/O completion.
  std::chrono::milliseconds pump_timeout{100};
  // Server-side: the PID the connecting client must have (the worker
  // the host actually launched). Checked via
  // GetNamedPipeClientProcessId; a mismatch rejects the connection
  // with kIpcPeerMismatch and the pipe keeps listening. MANDATORY at
  // connect() time: connect() rejects an unset expected_peer_pid
  // with kInvalidArgument (an unset PID means "accept anyone", which
  // defeats the squatting defense). Update it after create() with
  // set_expected_peer_pid() — e.g. when a worker relaunches with a
  // new PID.
  std::optional<std::uint32_t> expected_peer_pid;
  // Client-side: the PID the pipe server must have (the host that
  // launched this worker). Checked via GetNamedPipeServerProcessId;
  // a mismatch closes the handle with kIpcPeerMismatch. MANDATORY at
  // connect() time: connect() rejects an unset expected_host_pid
  // with kInvalidArgument. Update it after create() with
  // set_expected_host_pid().
  std::optional<std::uint32_t> expected_host_pid;
  // Server-side containment (REG-264): the SID text of an AppContainer that
  // may open this pipe in addition to the current user. Empty (the default)
  // keeps the pipe open to the current user SID alone, as before. Measured in
  // REG-263: without it a client inside a container is refused with Win32 5
  // (ERROR_ACCESS_DENIED) at CreateFileW; with it the round trip completes,
  // and the mandatory label makes no difference.
  std::string app_container_sid;
};

class named_pipe_transport {
 public:
  // Validates the options and the channel (null channel returns err
  // kInvalidArgument). Does NOT create the pipe — connect() does.
  static qcore::result<std::unique_ptr<named_pipe_transport>> create(
      pipe_transport_options options, channel* channel,
      qcore::logging::logger* logger = nullptr);

  ~named_pipe_transport();

  named_pipe_transport(const named_pipe_transport&) = delete;
  named_pipe_transport& operator=(const named_pipe_transport&) = delete;
  named_pipe_transport(named_pipe_transport&&) = delete;
  named_pipe_transport& operator=(named_pipe_transport&&) = delete;

  // Server: creates the pipe instance (FIRST_PIPE_INSTANCE +
  // REJECT_REMOTE_CLIENTS, DACL = current user SID only) and waits
  // for a client; on success the channel is notified via
  // on_transport_connected(). connect() does NOT issue the first
  // async read: pump() issues it (`if (connected && !read_pending)
  // issue_read()`), so no read can complete before the channel has
  // processed the connection.
  // Client: connects to the pipe (WaitNamedPipeW + CreateFileW) and
  // validates the server PID. A PID mismatch is err()
  // (kIpcPeerMismatch); a timeout is err() (kIpcTimeout); any other
  // Win32 failure is err() (kIpcTransportError). Calling connect()
  // while already connected returns err() (kInvalidArgument).
  // A server connect() may be called again after disconnect() to
  // listen for the next client (same instance is reused).
  //
  // MANDATORY PID CHECK (Step 2 fix batch): connect() REJECTS a
  // missing PID before touching the pipe — server side requires
  // expected_peer_pid, client side requires expected_host_pid —
  // with err() (kInvalidArgument). kInvalidArgument (not a transport
  // error) because no peer was contacted: the configuration itself is
  // invalid, the same code create() returns for other invalid
  // options. An unset PID would mean "accept any peer", which
  // silently defeats the pipe-squatting defense; fail closed instead.
  // Use set_expected_peer_pid() / set_expected_host_pid() to bind a
  // new PID (e.g. a relaunched worker) before the next connect().
  qcore::result<void> connect();

  // Updates the expected peer PID (server side) / expected host PID
  // (client side); takes effect on the NEXT connect() only — it never
  // re-validates an already-connected peer. There is no unset
  // operation: the PID check is mandatory, so a bound PID can only
  // be replaced, never removed. D-11: PID 0 is rejected with
  // kInvalidArgument (it would accept any peer); the previous
  // binding stays in effect on rejection. Like every other
  // transport call, pump-thread only (see the threading contract
  // above); in practice they are called between pump rounds,
  // while disconnected, before the next connect().
  qcore::result<void> set_expected_peer_pid(std::uint32_t pid);
  qcore::result<void> set_expected_host_pid(std::uint32_t pid);

  // One I/O round: drives channel.tick(), completes pending reads
  // (bytes go to channel.on_bytes_received) and writes the channel's
  // outbound bytes, waiting up to pump_timeout for I/O completion.
  // A broken pipe reports the disconnect to the channel
  // (on_transport_disconnected) and returns err() (kIpcNotConnected);
  // a structural violation in the received bytes returns that error
  // (the channel already closed itself). While disconnected, pump()
  // still drives channel.tick() (reconnect backoff) and returns ok().
  qcore::result<void> pump();

  // Server: disconnects the client (the instance stays for the next
  // connect()). Client: closes the handle. Does NOT close the
  // channel — the channel stays alive for a reconnect. Idempotent.
  void disconnect() noexcept;

  // disconnect() + release the handle and events. Idempotent.
  // D-14: completes pending callbacks through the channel's own
  // close path (exactly once); the destructor, by contrast,
  // fires no callbacks at all — call close() first whenever the
  // failure notifications are needed.
  void close() noexcept;

  bool is_connected() const noexcept;
  // True while an overlapped write is in flight or undelivered bytes remain
  // in the transport's write buffer.
  bool has_pending_write() const noexcept;
  // PID of the connected peer (0 when unknown / not connected).
  std::uint32_t peer_pid() const noexcept;

 private:
  named_pipe_transport() = default;
  friend void fail_writes_for_test(named_pipe_transport& transport) noexcept;

  struct impl;
  std::unique_ptr<impl> impl_;
};

#ifdef QASSIMZ_TESTING
// F-10 test seam: makes the next and subsequent writes fail as a
// broken pipe AFTER issue_write drained the channel queue, so a
// test can prove drained-but-undelivered bytes reach the
// channel's dropped-outbound accounting. Guarded under QASSIMZ_TESTING
// so shipped headers never expose it (same pattern as auth.hpp).
void fail_writes_for_test(named_pipe_transport& transport) noexcept;
#endif

}  // namespace qcore::ipc
