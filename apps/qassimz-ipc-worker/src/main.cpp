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
//   worker.ping     — replies with the payload unchanged (the
//                     supervisor's post-handshake liveness proof).
//   worker.shutdown — replies "bye", then the worker exits 0 after
//                     the response is flushed (the graceful-
//                     shutdown path the supervisor drives).
//   demo.echo     — replies with the payload unchanged.
//   demo.delay    — sleeps 300 ms, then replies with the payload
//                   (lets the host prove a request timeout).
//   demo.shutdown — replies "bye", then the worker exits 0 after the
//                   response is flushed (the graceful-shutdown path).
// worker.* are production handlers (production_handlers.hpp, every
// build); demo.* exist only in qassimz-ipc-worker-test.exe, the
// test-only worker target that alone defines QASSIMZ_TESTING —
// the shipping qassimz-ipc-worker.exe never carries them (D-04).
//
// Test modes (qassimz-ipc-worker-test.exe only,
// QASSIMZ_WORKER_TEST_MODE env — Phase 06 Step 2 supervisor fault
// tests; the production worker never reads the variable): "exit-immediately" exits 3 at startup;
// "never-handshake" connects raw and answers nothing;
// "wrong-version" writes one raw frame with protocol version 2;
// "bad-token" presents a flipped session token.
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
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include <windows.h>

#include <cstdio>
#include <exception>

#ifdef QASSIMZ_PACKAGED_CODEC_PROBE
#include "codec_runtime.hpp"
#include "first_frame_win32.hpp"
#include "qcore/ipc/first_frame.hpp"
#endif
#include "detail/win32_util.hpp"
#include "registration.hpp"
#include "qcore/error.hpp"
#include "qcore/ipc/auth.hpp"
#include "qcore/ipc/channel.hpp"
#include "qcore/ipc/protocol.hpp"
#include "qcore/ipc/router.hpp"
#include "qcore/ipc/transport.hpp"
#include "qcore/result.hpp"
#include "qcore/security/process_hardening.hpp"
#include "qcore/security/secret_buffer.hpp"

#include "demo_handlers.hpp"
#include "production_handlers.hpp"
#include "token_load.hpp"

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
  auto utf8 = qcore::ipc::detail::wide_to_utf8(value);
  // APP-02: the wide copy may hold the session token — zeroize it
  // before it leaves scope.
  qcore::security::secure_zero(value.data(),
                               value.size() * sizeof(wchar_t));
  return utf8;
}

// APP-02: token source holding the env-provided session token. The
// channel re-fetches per connection (Commit 8 rotation), so the
// source keeps the one authoritative copy; every other copy made
// during startup (hex text, decoded bytes, wide buffers) is
// zeroized, and the environment variable itself is removed.
// D-32: the authoritative copy lives in secret_buffer (heap-backed,
// wiped on destruction) instead of a plain array member.
class fixed_token_source final : public qcore::ipc::token_source {
 public:
  explicit fixed_token_source(qcore::ipc::session_token token) {
    auto stored = qcore::security::secret_buffer::from_bytes(token);
    if (stored.has_value()) {
      token_ = std::move(stored).take_value();
    }
    qcore::security::secure_zero(token.data(), token.size());
  }
  qcore::result<qcore::ipc::session_token> next_token() override {
    if (token_.size() != qcore::ipc::kSessionTokenBytes) {
      return qcore::result<qcore::ipc::session_token>::err(qcore::make_error(
          qcore::errors::kIoError, "session token storage failed",
          "qassimz.worker"));
    }
    qcore::ipc::session_token out{};
    std::copy(token_.bytes().begin(), token_.bytes().end(), out.begin());
    return qcore::result<qcore::ipc::session_token>::ok(out);
  }

 private:
  qcore::security::secret_buffer token_;
};

void scrub_env_var(const char* name) {
  const auto name_wide = qcore::ipc::detail::utf8_to_wide(name);
  if (name_wide.has_value()) {
    ::SetEnvironmentVariableW(name_wide.value().c_str(), nullptr);
  }
}

#ifdef QASSIMZ_TESTING
// Phase 06 Step 2 supervisor fault modes. The channel always
// speaks protocol v1 and auto-answers a peer handshake, so
// "never-handshake" and "wrong-version" cannot be produced
// through it — the test worker speaks raw pipe bytes instead.
// Testing builds only; production never reads
// QASSIMZ_WORKER_TEST_MODE.
enum class raw_test_mode : std::uint8_t { never_handshake, wrong_version };

int run_raw_test_mode(const std::string& pipe_name, raw_test_mode mode) {
  const auto name_wide = qcore::ipc::detail::utf8_to_wide(pipe_name);
  if (!name_wide.has_value()) {
    return 1;
  }
  // The supervisor launches the worker before creating the pipe
  // instance: wait for it to appear (bounded).
  HANDLE pipe = INVALID_HANDLE_VALUE;
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(5000);
  while (std::chrono::steady_clock::now() < deadline) {
    // Same SQOS as the real transport client (IPC-08): the server
    // may read our identity but never impersonate us.
    pipe = ::CreateFileW(name_wide.value().c_str(),
                         GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                         OPEN_EXISTING,
                         SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                         nullptr);
    if (pipe != INVALID_HANDLE_VALUE) {
      break;
    }
    const DWORD error = ::GetLastError();
    if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PIPE_BUSY) {
      break;
    }
    ::Sleep(50);
  }
  if (pipe == INVALID_HANDLE_VALUE) {
    return 1;
  }
  if (mode == raw_test_mode::wrong_version) {
    // One frame: u32 LE length + a handshake envelope whose
    // version byte is 2. The host's frame decoder must reject it
    // with kIpcUnsupportedVersion.
    std::vector<std::uint8_t> envelope;
    const auto push32 = [&envelope](std::uint32_t value) {
      for (unsigned i = 0; i < 4U; ++i) {
        envelope.push_back(
            static_cast<std::uint8_t>((value >> (8U * i)) & 0xFFU));
      }
    };
    envelope.push_back('Q');
    envelope.push_back('I');
    envelope.push_back('P');
    envelope.push_back('C');
    envelope.push_back(2U);  // version (unsupported)
    envelope.push_back(1U);  // kind = handshake
    envelope.push_back(0U);  // flags
    envelope.push_back(0U);  // reserved
    push32(0U);              // correlation id (low)
    push32(0U);              // correlation id (high)
    envelope.push_back(13U);  // type length (low)
    envelope.push_back(0U);   // type length (high)
    const std::string type = "ipc.handshake";
    envelope.insert(envelope.end(), type.begin(), type.end());
    push32(32U);  // payload length: the session token slot
    envelope.insert(envelope.end(), 32U, std::uint8_t{0});
    std::vector<std::uint8_t> frame;
    const auto frame_len =
        static_cast<std::uint32_t>(envelope.size());
    frame.reserve(4U + envelope.size());
    for (unsigned i = 0; i < 4U; ++i) {
      frame.push_back(
          static_cast<std::uint8_t>((frame_len >> (8U * i)) & 0xFFU));
    }
    frame.insert(frame.end(), envelope.begin(), envelope.end());
    DWORD written = 0;
    static_cast<void>(::WriteFile(pipe, frame.data(),
                                  static_cast<DWORD>(frame.size()),
                                  &written, nullptr));
    ::Sleep(500);
    ::CloseHandle(pipe);
    return 0;
  }
  // never-handshake: swallow whatever arrives (the host's
  // handshake frame), answer nothing, exit when the host's
  // handshake deadline closes the pipe.
  std::vector<std::uint8_t> buffer(4096);
  while (true) {
    DWORD read = 0;
    if (::ReadFile(pipe, buffer.data(),
                   static_cast<DWORD>(buffer.size()), &read,
                   nullptr) == FALSE ||
        read == 0) {
      break;
    }
  }
  ::CloseHandle(pipe);
  return 2;
}
#endif  // QASSIMZ_TESTING

}  // namespace

// wmain (not main): the pipe name arrives as UTF-16, so a non-Latin
// pipe name survives intact — a narrow main() would mangle it
// through the ANSI code page. MSVC selects wmainCRTStartup
// automatically for a console app that defines wmain; no /SUBSYSTEM
// or /ENTRY setting exists in cmake/QassimzCompiler.cmake, so none
// is needed here (unlike CommandLineToArgvW, this needs no new
// library dependency either — no shell32.lib, no LocalFree).
static int run_worker(int argc, wchar_t* argv[]) {
  // First statement of run_worker: harden subsequent dynamic LoadLibrary calls
  // (pre-entry import-table loads are restricted by /DEPENDENTLOADFLAG:0x800;
  // optional codec loading below does not change the default search path).
  const qcore::result<void> dll_hardened =
      qcore::security::harden_dll_loading(
          qcore::security::dll_search_scope::system32_only);
  if (!dll_hardened.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s\n",
                 dll_hardened.error().to_string().c_str());
    return 1;
  }

#ifdef QASSIMZ_PACKAGED_CODEC_PROBE
  if (argc == 2 && std::wstring_view(argv[1]) == L"--print-codec-pin") {
    const auto printed = qassimz::worker::print_codec_pin(stdout);
    if (!printed.has_value()) {
      std::fprintf(stderr, "qassimz-ipc-worker: %s\n",
                   printed.error().to_string().c_str());
      return 1;
    }
    return 0;
  }
  if (argc == 2 && std::wstring_view(argv[1]) == L"--check-codec-runtime") {
    const auto checked = qassimz::worker::check_packaged_codec_runtime();
    if (!checked.has_value()) {
      std::fprintf(stderr, "qassimz-ipc-worker: %s\n",
                   checked.error().to_string().c_str());
      return 1;
    }
    return 0;
  }
#endif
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

#ifdef QASSIMZ_TESTING
  // Supervisor fault modes (see run_raw_test_mode). Read once;
  // "exit-immediately" dies before any IPC setup so the
  // supervisor's crash-loop cap is what the test measures.
  const auto test_mode_result = read_env_utf8("QASSIMZ_WORKER_TEST_MODE");
  const std::string test_mode =
      test_mode_result.has_value() ? test_mode_result.value() : "";
  if (test_mode == "exit-immediately") {
    return 3;
  }
#endif

  // Session token (required): 64 hex chars in the environment.
  auto token_text_result = read_env_utf8(kTokenEnv);
  // APP-02: remove the token from the process environment immediately
  // (child processes and crash dumps must not inherit it), even if
  // parsing fails below.
  scrub_env_var(kTokenEnv);
  if (!token_text_result.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s\n",
                 token_text_result.error().to_string().c_str());
    return 1;
  }
  std::string token_text = std::move(token_text_result).take_value();
  // F-19: parse_session_token_hex wipes token_text on every path.
  auto token_result = qassimz::worker::parse_session_token_hex(token_text);
  if (!token_result.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s: %s\n", kTokenEnv,
                 token_result.error().message.c_str());
    return 1;
  }
  qcore::ipc::session_token token = std::move(token_result).take_value();
#ifdef QASSIMZ_TESTING
  if (test_mode == "bad-token") {
    // Present a flipped token: the host must reject the handshake
    // with kIpcInvalidToken instead of connecting.
    token[0] = static_cast<std::uint8_t>(
        static_cast<unsigned>(token[0]) ^ 0xFFU);
  }
#endif
  auto tokens = std::make_shared<fixed_token_source>(token);
  qcore::security::secure_zero(token.data(), token.size());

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

#ifdef QASSIMZ_TESTING
  if (test_mode == "never-handshake") {
    return run_raw_test_mode(pipe_name_utf8,
                             raw_test_mode::never_handshake);
  }
  if (test_mode == "wrong-version") {
    return run_raw_test_mode(pipe_name_utf8,
                             raw_test_mode::wrong_version);
  }
#endif

  // Router: the one registration entry point (D-04) — worker.*
  // production handlers in every build, demo.* only in the
  // qassimz-ipc-worker-test target (QASSIMZ_TESTING).
  bool shutdown_requested = false;
  qcore::ipc::router router;
  const auto handlers_registered =
      qassimz::worker::register_worker_handlers(router, shutdown_requested);
  if (!handlers_registered.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s\n",
                 handlers_registered.error().to_string().c_str());
    return 1;
  }
#ifdef QASSIMZ_PACKAGED_CODEC_PROBE
  const auto frame_registered = router.register_handler(
      std::string(qcore::ipc::kFirstFrameRequestType), qassimz::worker::decode_first_frame_request);
  if (!frame_registered.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s\n", frame_registered.error().to_string().c_str());
    return 1;
  }
#endif
#ifdef QASSIMZ_TESTING
  // APP-02 test seam (testing builds only): reports whether the
  // token variable survived startup scrubbing.
  const auto envcheck_registered = router.register_handler(
      "demo.envcheck",
      [](const std::vector<std::uint8_t>&) {
        const DWORD needed =
            ::GetEnvironmentVariableW(L"QASSIMZ_IPC_TOKEN", nullptr, 0);
        const bool present = needed != 0;
        const std::string answer = present ? "present" : "absent";
        return qcore::result<std::vector<std::uint8_t>>::ok(
            std::vector<std::uint8_t>(answer.begin(), answer.end()));
      });
  if (!envcheck_registered.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s\n",
                 envcheck_registered.error().to_string().c_str());
    return 1;
  }
  // Child-spawn probe (testing builds only): attempts to launch a
  // copy of this executable and reports whether the job object
  // allowed it. The supervisor's job carries an active-process
  // limit of 1 (Phase 06 Step 2), so the expected answer under
  // supervision is "blocked:<win32 error>". A spawned child is
  // terminated immediately — the probe measures permission, it
  // does not leave processes behind.
  const auto spawn_registered = router.register_handler(
      "demo.spawn",
      [](const std::vector<std::uint8_t>&) {
        std::vector<wchar_t> self_path(4096, L'\0');
        const DWORD length = ::GetModuleFileNameW(
            nullptr, self_path.data(),
            static_cast<DWORD>(self_path.size()));
        std::string answer;
        if (length == 0 || length >= self_path.size()) {
          answer = "blocked:" + std::to_string(::GetLastError());
        } else {
          STARTUPINFOW startup{};
          startup.cb = sizeof(startup);
          PROCESS_INFORMATION child{};
          std::wstring command(self_path.data(),
                               static_cast<std::size_t>(length));
          const BOOL spawned = ::CreateProcessW(
              command.c_str(), command.data(), nullptr, nullptr,
              FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup,
              &child);
          if (spawned == FALSE) {
            answer = "blocked:" + std::to_string(::GetLastError());
          } else {
            ::TerminateProcess(child.hProcess, 1);
            ::CloseHandle(child.hThread);
            ::CloseHandle(child.hProcess);
            answer = "spawned";
          }
        }
        return qcore::result<std::vector<std::uint8_t>>::ok(
            std::vector<std::uint8_t>(answer.begin(), answer.end()));
      });
  if (!spawn_registered.has_value()) {
    std::fprintf(stderr, "qassimz-ipc-worker: %s\n",
                 spawn_registered.error().to_string().c_str());
    return 1;
  }
#endif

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
    if (!pumped.has_value() && transport->is_connected()) {
      // APP-03: a pump failure on a live transport is reported, not
      // swallowed; disconnects still surface through channel state.
      std::fprintf(stderr, "qassimz-ipc-worker: pump failed: %s\n",
                   pumped.error().to_string().c_str());
    }
    if (shutdown_requested) {
      // APP-03: bounded drain — flush the "bye" response, but never
      // spin forever: two consecutive pumps with an empty outbound
      // queue mean the last write completed; a pump error or the
      // drain deadline ends the worker with exit 2 instead of an
      // unbounded (void)-pump loop.
      const auto drain_deadline = std::chrono::steady_clock::now() +
                                  std::chrono::milliseconds(2000);
      int drained = 0;
      while (true) {
        if (std::chrono::steady_clock::now() >= drain_deadline) {
          std::fprintf(stderr,
                       "qassimz-ipc-worker: shutdown drain timed out\n");
          return 2;
        }
#ifdef QASSIMZ_TESTING
        // Test seam: injected write delay so the drain bound is
        // exercisable (WorkerShutdownDrainDeliversBye).
        if (const auto delay = read_env_utf8("QASSIMZ_WORKER_DRAIN_DELAY_MS");
            delay.has_value()) {
          std::uint32_t delay_ms = 0;
          const std::string& delay_text = delay.value();
          const auto parsed_delay = std::from_chars(
              delay_text.data(), delay_text.data() + delay_text.size(),
              delay_ms);
          if (parsed_delay.ec == std::errc() &&
              parsed_delay.ptr == delay_text.data() + delay_text.size()) {
            ::Sleep(delay_ms);
          }
        }
#endif
        const auto flushed = transport->pump();
        if (!flushed.has_value()) {
          if (flushed.error().code == qcore::ipc::errors::kIpcNotConnected) {
            std::fprintf(stderr,
                         "qassimz-ipc-worker: peer disconnected during "
                         "shutdown drain: %s\n",
                         flushed.error().to_string().c_str());
            return 4;
          }
          std::fprintf(stderr, "qassimz-ipc-worker: drain pump failed: %s\n",
                       flushed.error().to_string().c_str());
          return 2;
        }
        if (channel->state() == qcore::ipc::channel_state::closed) {
          return 0;
        }
        if (channel->has_outbound() || transport->has_pending_write()) {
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

// Exception boundary for the whole worker: transport/channel receive and
// pump paths (complete_read -> on_bytes_received -> router dispatch) can
// throw (allocation failure, handler bugs). Without this boundary such
// an exception escapes wmain and the process dies via std::terminate
// with no diagnostic; catch, log, and exit 2 instead.
int wmain(int argc, wchar_t* argv[]) {
  try {
    return run_worker(argc, argv);
  } catch (const std::exception& ex) {
    std::fprintf(stderr, "qassimz-ipc-worker: unhandled exception: %s\n",
                 ex.what());
    return 2;
  } catch (...) {
    std::fprintf(stderr,
                 "qassimz-ipc-worker: unhandled non-standard exception\n");
    return 2;
  }
}
