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
// Single-threaded pump model: the application calls pump() in a loop
// on ONE thread; all channel interaction happens on that thread, so
// no locks are needed (the channel itself is not thread-safe).
// pump() drives channel.tick() every round, so timeouts, heartbeats
// and reconnect backoff all run off the same loop.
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
  // with kIpcPeerMismatch and the pipe keeps listening. Unset = any.
  std::optional<std::uint32_t> expected_peer_pid;
  // Client-side: the PID the pipe server must have (the host that
  // launched this worker). Checked via GetNamedPipeServerProcessId;
  // a mismatch closes the handle with kIpcPeerMismatch. Unset = any.
  std::optional<std::uint32_t> expected_host_pid;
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
  // on_transport_connected() and the first async read is issued.
  // Client: connects to the pipe (WaitNamedPipeW + CreateFileW) and
  // validates the server PID. A PID mismatch is err()
  // (kIpcPeerMismatch); a timeout is err() (kIpcTimeout); any other
  // Win32 failure is err() (kIpcTransportError). Calling connect()
  // while already connected returns err() (kInvalidArgument).
  // A server connect() may be called again after disconnect() to
  // listen for the next client (same instance is reused).
  qcore::result<void> connect();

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
  void close() noexcept;

  bool is_connected() const noexcept;
  // PID of the connected peer (0 when unknown / not connected).
  std::uint32_t peer_pid() const noexcept;

 private:
  named_pipe_transport() = default;

  struct impl;
  std::unique_ptr<impl> impl_;
};

}  // namespace qcore::ipc
