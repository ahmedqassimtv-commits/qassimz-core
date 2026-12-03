// apps/qassimz-ipc-worker — the standalone IPC demo worker
// (Phase 4, Step 2). Windows only: a console process that connects to
// a host over a Named Pipe, answers demo requests, and exits cleanly.
//
// Usage: qassimz-ipc-worker <pipe-name>
//   pipe name: full name, e.g. \\.\pipe\qassimz-ipc-<session> (argv,
//   not a secret; wmain, so a non-Latin pipe name survives intact).
//   Session token: QASSIMZ_IPC_TOKEN=<64 hex chars> in the
//   environment (per-process, never the command line — the token is
//   not visible in Task Manager). Required:
//   QASSIMZ_IPC_HOST_PID=<pid> — the host PID the pipe server must
//   have (defense against pipe squatting on the client side). The
//   worker fails startup (exit 1) when it is missing: an unset PID
//   would mean "accept any server".
//
// Request types (router):
//   demo.echo     — replies with the payload unchanged.
//   demo.delay    — sleeps 300 ms, then replies with the payload
//                   (lets the host prove a request timeout).
//   demo.shutdown — replies "bye", then the worker exits 0 after the
//                   response is flushed (the graceful-shutdown path).
//
// On a pipe break the worker does NOT exit: it retries the connection
// through the channel's reconnect state machine (bounded attempts +
// backoff + crash-loop stop). Exit codes: 0 = clean shutdown
// (demo.shutdown); 1 = startup failure (bad args / token / pipe);
// 2 = the channel closed unexpectedly (reconnect budget exhausted,
// bad token, ...).
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <windows.h>

#include "detail/win32_util.hpp"
#include "qcore/error.hpp"
#include "qcore/ipc/auth.hpp"
#include "qcore/ipc/channel.hpp"
#include "qcore/ipc/protocol.hpp"
#include "qcore/ipc/router.hpp"
#include "qcore/ipc/transport.hpp"
#include "qcore/result.hpp"
#include "qcore/security/process_hardening.hpp"

namespace {

constexpr const char* kTokenEnv = "QASSIMZ_IPC_TOKEN";
constexpr const char* kHostPidEnv = "QASSIMZ_IPC_HOST_PID";

qcore::error transport_error(const std::string& what, DWORD code) {
  return qcore::make_error(qcore::ipc::errors::kIpcTransportError,
                           what + " (win32=" + std::to_string(code) + ")",
                           "qcore.ipc");
}

// Reads one environment variable as UTF-8 (Wide API, Arabic-safe).
// Missing variable -> err(kNotFound); any other failure -> err().
qcore::result<std::string> read_env_utf8(const char* name) {
  const auto name_wide = qcore::ipc::detail::utf8_to_wide(name);
  if (!name_wide.has_value()) {
    return qcore::result<std::string>::err(name_wide.error());
  }
  const DWORD needed = ::GetEnvironmentVariableW(
      name_wide.value().c_str(), nullptr, 0);
  if (needed == 0) {
    const DWORD error = ::GetLastError();
    if (error == ERROR_ENVVAR_NOT_FOUND) {
      return qcore::result<std::string>::err(qcore::make_error(
          qcore::errors::kNotFound,
          std::string("missing environment variable: ") + name,
          "qcore.ipc"));
    }
    return qcore::result<std::string>::err(
        transport_error("GetEnvironmentVariable failed", error));
  }
  std::wstring value(static_cast<std::size_t>(needed), L'\0');
  const DWORD written = ::GetEnvironmentVariableW(
      name_wide.value().c_str(), value.data(), needed);
  if (written == 0) {
    return qcore::result<std::string>::err(
        transport_error("GetEnvironmentVariable failed", ::GetLastError()));
  }
  value.resize(static_cast<std::size_t>(written));
  return qcore::ipc::detail::wide_to_utf8(value);
}

}  // namespace

// wmain (not main): the pipe name arrives as UTF-16, so a non-Latin
// pipe name survives intact — a narrow main() would mangle it
// through the ANSI code page. MSVC selects wmainCRTStartup
// automatically for a console app that defines wmain; no /SUBSYSTEM
// or /ENTRY setting exists in cmake/QassimzCompiler.cmake, so none
// is needed here (unlike CommandLineToArgvW, this needs no new
// library dependency either — no shell32.lib, no LocalFree).
int wmain(int argc, wchar_t* argv[]) {
  // First statement of wmain: harden subsequent dynamic LoadLibrary calls
  // (pre-entry import-table loads are restricted by /DEPENDENTLOADFLAG:0x800;
  // no side-by-side DLLs ship beside qassimz-ipc-worker.exe).
  const qcore::result<void> dll_hardened =
      qcore::security::harden_dll_loading(
          qcore::security::dll_search_scope::system32_only);
  if (!dll_hardened.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s\n",
                 dll_hardened.error().to_string().c_str());
    return 1;
  }

  if (argc != 2) {
    std::fprintf(stderr, "usage: qassimz-ipc-worker <pipe-name>\n");
    return 1;
  }
  // NOT const: take_value() is &&-qualified, and moving a const result
  // yields const&& (C2662 — run #43, same class as run #32; see
  // CI_GUARDRAILS.md §2/§6.1).
  auto pipe_name = qcore::ipc::detail::wide_to_utf8(argv[1]);
  if (!pipe_name.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s\n",
                 pipe_name.error().to_string().c_str());
    return 1;
  }
  const std::string pipe_name_utf8 = std::move(pipe_name).take_value();

  // Session token (required): 64 hex chars in the environment.
  const auto token_text = read_env_utf8(kTokenEnv);
  if (!token_text.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s\n",
                 token_text.error().to_string().c_str());
    return 1;
  }
  const auto token_bytes =
      qcore::ipc::detail::hex_decode(token_text.value());
  if (!token_bytes.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s is not valid hex\n",
                 kTokenEnv);
    return 1;
  }
  if (token_bytes.value().size() != qcore::ipc::kSessionTokenBytes) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s must be %u hex chars\n",
                 kTokenEnv,
                 static_cast<unsigned int>(
                     2U * qcore::ipc::kSessionTokenBytes));
    return 1;
  }
  qcore::ipc::session_token token{};
  std::copy(token_bytes.value().begin(), token_bytes.value().end(),
            token.begin());
  auto tokens =
      std::make_shared<qcore::ipc::deterministic_token_source>(token);

  // Host PID (REQUIRED, fail closed): the server this client will
  // accept. The transport's connect() rejects an unset expected PID,
  // so a worker launched without QASSIMZ_IPC_HOST_PID must fail
  // startup (exit 1) instead of connecting to any pipe server.
  std::uint32_t expected_host_pid = 0;
  const auto host_pid_text = read_env_utf8(kHostPidEnv);
  if (!host_pid_text.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s\n",
                 host_pid_text.error().to_string().c_str());
    return 1;
  }
  if (host_pid_text.value().empty()) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s must not be empty\n",
                 kHostPidEnv);
    return 1;
  }
  const std::string& text = host_pid_text.value();
  const auto parsed = std::from_chars(text.data(),
                                      text.data() + text.size(),
                                      expected_host_pid);
  if (parsed.ec != std::errc() || parsed.ptr != text.data() + text.size() ||
      expected_host_pid == 0) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s is not a decimal pid\n",
                 kHostPidEnv);
    return 1;
  }

  // Router: the three demo request types. The worker never sends
  // requests, so the channel's response callback never fires.
  bool shutdown_requested = false;
  qcore::ipc::router router;
  const auto echo_registered = router.register_handler(
      "demo.echo",
      [](const std::vector<std::uint8_t>& payload) {
        return qcore::result<std::vector<std::uint8_t>>::ok(payload);
      });
  if (!echo_registered.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s\n",
                 echo_registered.error().to_string().c_str());
    return 1;
  }
  const auto delay_registered = router.register_handler(
      "demo.delay",
      [](const std::vector<std::uint8_t>& payload) {
        ::Sleep(300);
        return qcore::result<std::vector<std::uint8_t>>::ok(payload);
      });
  if (!delay_registered.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s\n",
                 delay_registered.error().to_string().c_str());
    return 1;
  }
  const auto shutdown_registered = router.register_handler(
      "demo.shutdown",
      [&shutdown_requested](
          const std::vector<std::uint8_t>& /*payload*/) {
        shutdown_requested = true;
        return qcore::result<std::vector<std::uint8_t>>::ok(
            std::vector<std::uint8_t>{'b', 'y', 'e'});
      });
  if (!shutdown_registered.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s\n",
                 shutdown_registered.error().to_string().c_str());
    return 1;
  }

  // Channel: the peer is the host (may call every type). Declared
  // BEFORE the transport so the transport is destroyed first.
  qcore::ipc::channel_options options;
  options.peer_role = qcore::ipc::role::host;
  options.expected_peer_pid = expected_host_pid;
  auto channel_made = qcore::ipc::channel::create(
      options, std::make_shared<qcore::ipc::system_clock_source>(), tokens,
      std::make_shared<qcore::ipc::default_authorizer>(), &router,
      [](std::uint64_t /*id*/,
         const qcore::result<qcore::ipc::envelope>& /*outcome*/) {});
  if (!channel_made.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s\n",
                 channel_made.error().to_string().c_str());
    return 1;
  }
  auto channel = std::move(channel_made).take_value();

  qcore::ipc::pipe_transport_options transport_options;
  transport_options.pipe_name = pipe_name_utf8;
  transport_options.is_server = false;
  transport_options.connect_timeout = std::chrono::milliseconds(5000);
  transport_options.pump_timeout = std::chrono::milliseconds(50);
  transport_options.expected_host_pid = expected_host_pid;
  auto transport_made = qcore::ipc::named_pipe_transport::create(
      transport_options, channel.get());
  if (!transport_made.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s\n",
                 transport_made.error().to_string().c_str());
    return 1;
  }
  auto transport = std::move(transport_made).take_value();

  const auto connected = transport->connect();
  if (!connected.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: connect failed: %s\n",
                 connected.error().to_string().c_str());
    return 1;
  }
  const auto shaken = channel->begin_handshake();
  if (!shaken.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: handshake failed: %s\n",
                 shaken.error().to_string().c_str());
    return 1;
  }

  while (true) {
    const auto pumped = transport->pump();
    (void)pumped;  // disconnects surface through the channel state
    if (shutdown_requested) {
      // Flush the "bye" response: two consecutive pumps with an empty
      // outbound queue mean the last write completed. If the channel
      // closed meanwhile the peer is gone; shutdown was requested, so
      // the worker is done either way.
      int drained = 0;
      while (true) {
        const auto flushed = transport->pump();
        (void)flushed;
        if (channel->state() == qcore::ipc::channel_state::closed) {
          return 0;
        }
        if (channel->has_outbound()) {
          drained = 0;
        } else if (++drained >= 2) {
          return 0;
        }
      }
    }
    if (channel->state() == qcore::ipc::channel_state::closed) {
      return 2;
    }
    if (!transport->is_connected() && channel->reconnect_due()) {
      const auto reconnected = transport->connect();
      if (!reconnected.has_value()) {
        channel->on_reconnect_failed();
      } else {
        const auto re_shaken = channel->begin_handshake();
        if (!re_shaken.has_value()) {
          std::fprintf(stderr,
                       "qassimz-ipc-worker: re-handshake failed: %s\n",
                       re_shaken.error().to_string().c_str());
          return 2;
        }
      }
    }
    if (!transport->is_connected()) {
      // pump() returns at once while disconnected (nothing to wait
      // on): pace the loop so it does not spin the CPU.
      ::Sleep(10);
    }
  }
}
