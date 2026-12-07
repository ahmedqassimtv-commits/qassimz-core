// qcore::ipc Windows transport tests (Phase 4, Step 2) — the 7 fault
// scenarios from docs/PHASE_04_IPC_PLAN.md §8, proven on real Named
// Pipes on the CI runner.
//
// Windows only: the whole file is #ifdef _WIN32-guarded (the pure
// headers above parse on Linux; the test target still compiles an
// empty TU there). Two shapes of test:
//   * in-process: host + worker channel, each with its own
//     named_pipe_transport, pumped by the test thread. Both
//     connect() calls block until the rendezvous, so the worker side
//     runs on a helper thread (connect_pair) and GTest assertions
//     stay on the test thread.
//   * real worker: the demo worker exe (apps/qassimz-ipc-worker,
//     built next to this test binary — see the CMakeLists) is
//     launched for real inside a Job Object, killed for real, and
//     shut down for real. The host side is this test's channel +
//     transport.
//
// Pure-logic parts of scenarios 3/4/5/6 are already covered by the
// Step 1 channel/framing tests (see the per-test notes); these tests
// prove the same faults END TO END over a real pipe, plus the parts
// that only exist on the transport (PID checks, token over the pipe,
// job kill).
//
// Timing: every wait is bounded (pump_until deadlines, 2 s connect
// timeouts). No test sleeps blindly; the demo.delay handler sleeps
// 300 ms inside the worker channel, which is what makes the request
// timeout deterministic.
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "qcore/ipc/auth.hpp"
#include "qcore/ipc/channel.hpp"
#include "qcore/ipc/framing.hpp"
#include "qcore/ipc/process.hpp"
#include "qcore/ipc/protocol.hpp"
#include "qcore/ipc/router.hpp"
#include "qcore/ipc/transport.hpp"
#include "qcore/error.hpp"
#include "qcore/result.hpp"

#ifdef _WIN32
#include <atomic>
#include <thread>

#include <windows.h>

#include "detail/win32_util.hpp"

namespace {

using qcore::ipc::channel;
using qcore::ipc::channel_state;
using qcore::ipc::child_process;
using qcore::ipc::child_process_options;
using qcore::ipc::default_authorizer;
using qcore::ipc::deterministic_token_source;
using qcore::ipc::envelope;
using qcore::ipc::job_object;
using qcore::ipc::named_pipe_transport;
using qcore::ipc::pipe_transport_options;
using qcore::ipc::role;
using qcore::ipc::router;
using qcore::ipc::session_token;
using qcore::ipc::system_clock_source;
using qcore::ipc::token_source;

// Step 2 fault-scenario tests (Windows only, real Named Pipes).
class IpcTransportTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const auto echo_registered = worker_router_.register_handler(
        "demo.echo", [](const std::vector<std::uint8_t>& payload) {
          return qcore::result<std::vector<std::uint8_t>>::ok(payload);
        });
    ASSERT_TRUE(echo_registered.has_value());
    const auto delay_registered = worker_router_.register_handler(
        "demo.delay", [](const std::vector<std::uint8_t>& payload) {
          ::Sleep(300);
          return qcore::result<std::vector<std::uint8_t>>::ok(payload);
        });
    ASSERT_TRUE(delay_registered.has_value());
  }

  channel::response_callback capture_responses() {
    return [this](std::uint64_t id, qcore::result<envelope> outcome) {
      responses_.emplace_back(id, std::move(outcome));
    };
  }

  channel::response_callback ignore_responses() {
    return [](std::uint64_t /*id*/,
              const qcore::result<envelope>& /*outcome*/) {};
  }

  std::string unique_pipe_name() {
    const ::testing::TestInfo* info =
        ::testing::UnitTest::GetInstance()->current_test_info();
    const std::string test_name =
        info == nullptr ? "unknown" : info->name();
    return "\\\\.\\pipe\\qassimz-ipc-test-" +
           std::to_string(::GetCurrentProcessId()) + "-" + test_name +
           "-" + std::to_string(pipe_counter_++);
  }

  // In-process pairs run both ends in this process: each side's
  // expected PID is the test process itself.
  std::uint32_t self_pid() {
    return static_cast<std::uint32_t>(::GetCurrentProcessId());
  }

  // One-line state snapshot for failure diagnostics (Instinct patch):
  // appended to the failing pump_until ASSERTs so CI #45 shows WHY a
  // connection never completed, not just that it timed out.
  static std::string describe(const channel* c,
                              const named_pipe_transport* t) {
    return "state=" + std::to_string(static_cast<int>(c->state())) +
           " connected=" + (t->is_connected() ? "1" : "0") +
           " peer_pid=" + std::to_string(t->peer_pid()) +
           " outbound=" + (c->has_outbound() ? "1" : "0");
  }

  std::unique_ptr<channel> make_channel(
      role peer_role, const std::shared_ptr<token_source>& tokens,
      channel::response_callback on_response, router* router,
      std::optional<std::uint32_t> expected_peer_pid = std::nullopt,
      std::chrono::milliseconds request_timeout =
          std::chrono::milliseconds(5000),
      qcore::ipc::timeout_policy timeouts = qcore::ipc::timeout_policy{}) {
    qcore::ipc::channel_options options;
    options.peer_role = peer_role;
    options.expected_peer_pid = expected_peer_pid;
    options.timeouts = timeouts;
    options.timeouts.request_timeout = request_timeout;
    auto made = channel::create(
        options, std::make_shared<system_clock_source>(), tokens,
        std::make_shared<default_authorizer>(), router,
        std::move(on_response));
    if (!made.has_value()) {
      ADD_FAILURE() << made.error().to_string();
      return nullptr;
    }
    return std::move(made).take_value();
  }

  std::unique_ptr<named_pipe_transport> make_transport(
      const std::string& pipe_name, bool is_server, channel* channel,
      std::optional<std::uint32_t> expected_peer_pid = std::nullopt,
      std::optional<std::uint32_t> expected_host_pid = std::nullopt,
      std::chrono::milliseconds connect_timeout =
          std::chrono::milliseconds(2000)) {
    pipe_transport_options options;
    options.pipe_name = pipe_name;
    options.is_server = is_server;
    options.connect_timeout = connect_timeout;
    options.pump_timeout = std::chrono::milliseconds(5);
    options.expected_peer_pid = expected_peer_pid;
    options.expected_host_pid = expected_host_pid;
    auto made = named_pipe_transport::create(options, channel);
    if (!made.has_value()) {
      ADD_FAILURE() << made.error().to_string();
      return nullptr;
    }
    return std::move(made).take_value();
  }

  // Connects an in-process host/worker pair: the worker side runs on
  // a helper thread (both connect() calls block until the rendezvous)
  // and each side touches only its own channel/transport, so there is
  // no cross-thread access. The thread is ALWAYS joined before any
  // assertion (a failed ASSERT must never strand a running thread —
  // its destructor would terminate the test binary).
  void connect_pair(named_pipe_transport* host_transport,
                    channel* host_channel,
                    named_pipe_transport* worker_transport,
                    channel* worker_channel) {
    struct outcome {
      bool connected = false;
      std::string connect_error;
      bool shaken = false;
      std::string shake_error;
    };
    outcome worker_outcome;
    std::thread worker_thread([&] {
      const auto connected = worker_transport->connect();
      worker_outcome.connected = connected.has_value();
      if (!connected.has_value()) {
        worker_outcome.connect_error = connected.error().to_string();
        return;
      }
      const auto shaken = worker_channel->begin_handshake();
      worker_outcome.shaken = shaken.has_value();
      if (!shaken.has_value()) {
        worker_outcome.shake_error = shaken.error().to_string();
      }
    });
    const auto host_connected = host_transport->connect();
    bool host_shaken = false;
    std::string host_shake_error;
    if (host_connected.has_value()) {
      const auto shaken = host_channel->begin_handshake();
      host_shaken = shaken.has_value();
      if (!shaken.has_value()) {
        host_shake_error = shaken.error().to_string();
      }
    }
    worker_thread.join();
    ASSERT_TRUE(host_connected.has_value())
        << host_connected.error().to_string();
    ASSERT_TRUE(host_shaken) << host_shake_error;
    ASSERT_TRUE(worker_outcome.connected) << worker_outcome.connect_error;
    ASSERT_TRUE(worker_outcome.shaken) << worker_outcome.shake_error;
  }

  // Connects a server transport to a (possibly slow-starting) real
  // worker: retries a timed-out connect() up to 3 times, then starts
  // the handshake once. A timeout leaves the pipe instance intact
  // (CancelIoEx cancels only the pending ConnectNamedPipe, and reaps
  // it), so retrying is safe; any non-timeout error fails immediately.
  void connect_host_to_worker(named_pipe_transport* host_transport,
                              channel* host_channel) {
    for (int attempt = 0; attempt < 3; ++attempt) {
      const auto connected = host_transport->connect();
      if (connected.has_value()) {
        const auto shaken = host_channel->begin_handshake();
        ASSERT_TRUE(shaken.has_value()) << shaken.error().to_string();
        return;
      }
      ASSERT_EQ(connected.error().code,
                qcore::ipc::errors::kIpcTimeout)
          << connected.error().to_string();
    }
    FAIL() << "host connect() timed out 3 times — the worker never arrived";
  }

  // Pumps the transports until `pred` holds or the deadline passes.
  // Returns whether the predicate held. pump() blocks up to
  // pump_timeout (5 ms) while connected; while disconnected it
  // returns at once, so the loop sleeps 1 ms to avoid a hot spin.
  template <typename Predicate>
  bool pump_until(Predicate&& pred, std::chrono::milliseconds timeout,
                  named_pipe_transport* host,
                  named_pipe_transport* worker = nullptr) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
      if (pred()) {
        return true;
      }
      if (host != nullptr) {
        const auto pumped = host->pump();
        (void)pumped;
      }
      if (worker != nullptr) {
        const auto pumped = worker->pump();
        (void)pumped;
      }
      if (pred()) {
        return true;
      }
      if ((host == nullptr || !host->is_connected()) &&
          (worker == nullptr || !worker->is_connected())) {
        ::Sleep(1);
      }
    }
    return pred();
  }

  // Path of the demo worker exe: it is built next to this test binary
  // (shared RUNTIME_OUTPUT_DIRECTORY — see the CMakeLists).
  std::string worker_exe_path() {
    wchar_t buffer[MAX_PATH];
    const DWORD length = ::GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) {
      return {};
    }
    std::wstring path(buffer, length);
    const std::size_t slash = path.find_last_of(L"\\/");
    const std::wstring dir =
        slash == std::wstring::npos
            ? std::wstring{}
            : path.substr(0, slash + 1U);
    const auto exe = qcore::ipc::detail::wide_to_utf8(
        dir + L"qassimz-ipc-worker-test.exe");
    if (!exe.has_value()) {
      return {};
    }
    return exe.value();
  }

  // Launches the real worker exe on `pipe_name` with the given session
  // token (hex-encoded for the environment) inside `job` (may be null).
  // Returns nullptr on failure and records the error in launch_error_ —
  // the caller decides whether that is a FAIL or a GTEST_SKIP (the
  // job-kill test skips when the runner forbids nested jobs; the
  // graceful-shutdown test fails, so a real launch bug is never hidden
  // by a skip).
  std::unique_ptr<child_process> launch_worker(
      const std::string& pipe_name, const session_token& token,
      job_object* job) {
    return launch_worker_with_host_pid(
        pipe_name, token, job,
        std::to_string(::GetCurrentProcessId()));
  }

  // launch_worker variant for the missing/invalid-PID tests (PR D
  // item 5): host_pid_env = std::nullopt omits QASSIMZ_IPC_HOST_PID
  // from env_extra entirely (the child then inherits only what the
  // test process itself carries — the missing-PID test asserts the
  // variable is absent from its own environment first, so a polluted
  // environment fails loudly instead of passing for the wrong
  // reason). The token is always valid: the worker validates it
  // before the PID, so an invalid token would mask the PID path.
  std::unique_ptr<child_process> launch_worker_with_host_pid(
      const std::string& pipe_name, const session_token& token,
      job_object* job,
      const std::optional<std::string>& host_pid_env) {
    const std::string exe = worker_exe_path();
    if (exe.empty()) {
      launch_error_ = "worker exe not found next to the test binary";
      return nullptr;
    }
    const std::string token_hex =
        qcore::ipc::detail::hex_encode(token.data(), token.size());
    child_process_options options;
    options.exe_path = exe;
    options.arguments = pipe_name;
    options.env_extra = {{"QASSIMZ_IPC_TOKEN", token_hex}};
    if (host_pid_env.has_value()) {
      options.env_extra.emplace_back("QASSIMZ_IPC_HOST_PID",
                                     host_pid_env.value());
    }
    auto launched = child_process::launch(options, job);
    if (!launched.has_value()) {
      launch_error_ = launched.error().to_string();
      return nullptr;
    }
    return std::move(launched).take_value();
  }

  // Connects a bare pipe handle (no transport, no channel) and writes
  // `bytes`, then closes. Returns false on any failure (no ASSERTs:
  // the caller joins the listener thread BEFORE asserting, so a
  // failure here can never strand that thread).
  bool rogue_write(const std::string& pipe_name,
                   const std::vector<std::uint8_t>& bytes,
                   const std::atomic<bool>& listener_done) {
    const auto name = qcore::ipc::detail::utf8_to_wide(pipe_name);
    if (!name.has_value()) {
      return false;
    }
    // Retry for up to 5 s: the server instance may not exist yet
    // (FILE_NOT_FOUND / SEM_TIMEOUT) or may be momentarily busy
    // (PIPE_BUSY) — a single shot races the listener thread.
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
      if (::WaitNamedPipeW(name.value().c_str(), 200) != TRUE) {
        const DWORD error = ::GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_SEM_TIMEOUT) {
          return false;
        }
        ::Sleep(5);
        continue;
      }
      HANDLE rogue = ::CreateFileW(name.value().c_str(),
                                   GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                                   OPEN_EXISTING,
                                   SECURITY_SQOS_PRESENT |
                                       SECURITY_IDENTIFICATION,
                                   nullptr);
      if (rogue == INVALID_HANDLE_VALUE) {
        if (::GetLastError() == ERROR_PIPE_BUSY) {
          ::Sleep(5);
          continue;
        }
        return false;
      }
      DWORD written = 0;
      const BOOL ok = ::WriteFile(rogue, bytes.data(),
                                  static_cast<DWORD>(bytes.size()), &written,
                                  nullptr);
      const auto listener_deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(5);
      while (!listener_done.load() &&
             std::chrono::steady_clock::now() < listener_deadline) {
        ::Sleep(1);
      }
      ::CloseHandle(rogue);
      return listener_done.load() && ok == TRUE &&
             written == static_cast<DWORD>(bytes.size());
    }
    return false;
  }

  router worker_router_;
  std::vector<std::pair<std::uint64_t, qcore::result<envelope>>> responses_;
  int pipe_counter_ = 0;
  std::string launch_error_;
};

// Scenario 1 — a standalone worker handles a request (in-process
// pair over a real pipe: the channel + transport + router, end to
// end; the real-exe version is proven in the graceful-shutdown and
// crash-recovery tests below).
TEST_F(IpcTransportTest, EchoRoundTrip) {
  const std::string pipe = unique_pipe_name();
  auto tokens = std::make_shared<deterministic_token_source>(
      deterministic_token_source::default_token());
  auto host_channel = make_channel(role::worker, tokens,
                                   capture_responses(), nullptr);
  ASSERT_NE(host_channel, nullptr);
  auto worker_channel = make_channel(role::host, tokens,
                                     ignore_responses(), &worker_router_);
  ASSERT_NE(worker_channel, nullptr);
  auto host_transport =
      make_transport(pipe, true, host_channel.get(), self_pid());
  ASSERT_NE(host_transport, nullptr);
  auto worker_transport =
      make_transport(pipe, false, worker_channel.get(), std::nullopt,
                     self_pid());
  ASSERT_NE(worker_transport, nullptr);

  connect_pair(host_transport.get(), host_channel.get(),
               worker_transport.get(), worker_channel.get());
  ASSERT_TRUE(pump_until(
      [&] {
        return host_channel->state() == channel_state::connected &&
               worker_channel->state() == channel_state::connected;
      },
      std::chrono::milliseconds(5000), host_transport.get(),
      worker_transport.get()))
      << "host{" << describe(host_channel.get(), host_transport.get())
      << "} worker{"
      << describe(worker_channel.get(), worker_transport.get()) << "}";

  const auto sent = host_channel->send_request(
      "demo.echo", std::vector<std::uint8_t>{'h', 'e', 'l', 'l', 'o'});
  ASSERT_TRUE(sent.has_value()) << sent.error().to_string();
  ASSERT_TRUE(pump_until([&] { return !responses_.empty(); },
                         std::chrono::milliseconds(5000),
                         host_transport.get(), worker_transport.get()));
  ASSERT_EQ(responses_.size(), 1U);
  const auto& outcome = responses_.front().second;
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  EXPECT_EQ(outcome.value().payload,
            (std::vector<std::uint8_t>{'h', 'e', 'l', 'l', 'o'}));
}

// F-10 (Order 49 Batch 4): bytes the transport drained from the
// channel queue (take_outbound) and then failed to write must reach
// dropped_outbound_bytes(). Before the fix they vanished: the queue
// was already empty, so drop_outbound accounted nothing, and the
// write_buffer remainder was cleared uncounted on teardown.
//
// Win32-only: this proves the real named-pipe transport path. The
// write failure is injected with fail_writes_for_test AFTER the
// drain (issue_write moved the frame into write_buffer), which is
// exactly the loss point. The counter must grow by the exact
// drained frame size — no byte was confirmed written.
TEST_F(IpcTransportTest, F10_WriteFailureAfterDrainCountsDroppedBytes) {
  const std::string pipe = unique_pipe_name();
  auto tokens = std::make_shared<deterministic_token_source>(
      deterministic_token_source::default_token());
  auto host_channel = make_channel(role::worker, tokens,
                                   capture_responses(), nullptr);
  ASSERT_NE(host_channel, nullptr);
  auto worker_channel = make_channel(role::host, tokens,
                                     ignore_responses(), &worker_router_);
  ASSERT_NE(worker_channel, nullptr);
  auto host_transport =
      make_transport(pipe, true, host_channel.get(), self_pid());
  ASSERT_NE(host_transport, nullptr);
  auto worker_transport =
      make_transport(pipe, false, worker_channel.get(), std::nullopt,
                     self_pid());
  ASSERT_NE(worker_transport, nullptr);

  connect_pair(host_transport.get(), host_channel.get(),
               worker_transport.get(), worker_channel.get());
  ASSERT_TRUE(pump_until(
      [&] {
        return host_channel->state() == channel_state::connected &&
               worker_channel->state() == channel_state::connected;
      },
      std::chrono::milliseconds(5000), host_transport.get(),
      worker_transport.get()))
      << "host{" << describe(host_channel.get(), host_transport.get())
      << "} worker{"
      << describe(worker_channel.get(), worker_transport.get()) << "}";

  const std::vector<std::uint8_t> payload(1000, 0xAB);
  envelope expected;
  expected.kind = qcore::ipc::message_kind::event;
  expected.type = "demo.echo";
  expected.payload = payload;
  const auto encoded = qcore::ipc::encode_frame(expected);
  ASSERT_TRUE(encoded.has_value()) << encoded.error().to_string();
  const std::uint64_t drained = encoded.value().size();

  const std::uint64_t dropped_before =
      host_channel->dropped_outbound_bytes();
  fail_writes_for_test(*host_transport);
  const auto sent = host_channel->send_event("demo.echo", payload);
  ASSERT_TRUE(sent.has_value()) << sent.error().to_string();
  ASSERT_TRUE(host_channel->has_outbound());

  ASSERT_TRUE(pump_until(
      [&] {
        return host_channel->dropped_outbound_bytes() > dropped_before;
      },
      std::chrono::milliseconds(5000), host_transport.get(),
      worker_transport.get()))
      << "host{" << describe(host_channel.get(), host_transport.get())
      << "}";
  EXPECT_EQ(host_channel->dropped_outbound_bytes() - dropped_before,
            drained);
  EXPECT_FALSE(host_transport->is_connected());
}

// IPC-02 (defect sweep Commit 2): destroying a transport while a
// read is pending must reap the cancelled operation before the
// OVERLAPPED/buffers are freed. The loop shakes the race out under
// ASan: pre-fix, disconnect_pipe cancelled and freed immediately, so
// a late completion could write into freed memory (heap-use-after-
// free); post-fix the teardown is clean every iteration, and a fresh
// pair on a new pipe still round-trips afterwards.
TEST_F(IpcTransportTest, CancelPendingReadNoUaf) {
  for (int iteration = 0; iteration < 50; ++iteration) {
    const std::string pipe = unique_pipe_name();
    auto tokens = std::make_shared<deterministic_token_source>(
        deterministic_token_source::default_token());
    auto host_channel = make_channel(role::worker, tokens,
                                     capture_responses(), nullptr);
    ASSERT_NE(host_channel, nullptr);
    auto worker_channel = make_channel(role::host, tokens,
                                       ignore_responses(), &worker_router_);
    ASSERT_NE(worker_channel, nullptr);
    auto host_transport =
        make_transport(pipe, true, host_channel.get(), self_pid());
    ASSERT_NE(host_transport, nullptr);
    auto worker_transport =
        make_transport(pipe, false, worker_channel.get(), std::nullopt,
                       self_pid());
    ASSERT_NE(worker_transport, nullptr);
    connect_pair(host_transport.get(), host_channel.get(),
                 worker_transport.get(), worker_channel.get());
    ASSERT_TRUE(pump_until(
        [&] {
          return host_channel->state() == channel_state::connected &&
                 worker_channel->state() == channel_state::connected;
        },
        std::chrono::milliseconds(5000), host_transport.get(),
        worker_transport.get()));
    // One more pump round so both sides sit on a pending overlapped
    // read with no data in flight, then destroy the host transport
    // immediately — the pending read is cancelled mid-flight.
    const auto host_pumped = host_transport->pump();
    (void)host_pumped;
    const auto worker_pumped = worker_transport->pump();
    (void)worker_pumped;
    host_transport.reset();
    worker_transport.reset();
  }
  // No state corruption: a fresh pair still serves an echo.
  const std::string pipe = unique_pipe_name();
  auto tokens = std::make_shared<deterministic_token_source>(
      deterministic_token_source::default_token());
  auto host_channel = make_channel(role::worker, tokens,
                                   capture_responses(), nullptr);
  ASSERT_NE(host_channel, nullptr);
  auto worker_channel = make_channel(role::host, tokens,
                                     ignore_responses(), &worker_router_);
  ASSERT_NE(worker_channel, nullptr);
  auto host_transport =
      make_transport(pipe, true, host_channel.get(), self_pid());
  ASSERT_NE(host_transport, nullptr);
  auto worker_transport =
      make_transport(pipe, false, worker_channel.get(), std::nullopt,
                     self_pid());
  ASSERT_NE(worker_transport, nullptr);
  connect_pair(host_transport.get(), host_channel.get(),
               worker_transport.get(), worker_channel.get());
  ASSERT_TRUE(pump_until(
      [&] {
        return host_channel->state() == channel_state::connected &&
               worker_channel->state() == channel_state::connected;
      },
      std::chrono::milliseconds(5000), host_transport.get(),
      worker_transport.get()));
  const auto sent = host_channel->send_request(
      "demo.echo", std::vector<std::uint8_t>{'o', 'k'});
  ASSERT_TRUE(sent.has_value()) << sent.error().to_string();
  ASSERT_TRUE(pump_until([&] { return !responses_.empty(); },
                         std::chrono::milliseconds(5000),
                         host_transport.get(), worker_transport.get()));
  ASSERT_TRUE(responses_.front().second.has_value());
}

// Scenario 2 — worker crash: the host detects the broken pipe,
// enters reconnecting, and a relaunched worker (same pipe, same job)
// serves requests again. The PID check STAYS ON across the relaunch:
// the host transport binds the first worker's pid at creation, and
// the test re-binds the relaunched worker's NEW pid with
// set_expected_peer_pid() before reconnecting (the plan §9 open
// point, now closed) — the check itself is proven in
// PidMismatchRejected.
TEST_F(IpcTransportTest, WorkerCrashAndRecover) {
  const std::string pipe = unique_pipe_name();
  const session_token token =
      deterministic_token_source::default_token();
  auto tokens =
      std::make_shared<deterministic_token_source>(token);
  auto host_channel = make_channel(role::worker, tokens,
                                   capture_responses(), nullptr);
  ASSERT_NE(host_channel, nullptr);

  auto job_made = job_object::create();
  ASSERT_TRUE(job_made.has_value()) << job_made.error().to_string();
  auto job = std::move(job_made).take_value();

  auto worker = launch_worker(pipe, token, job.get());
  ASSERT_NE(worker, nullptr) << launch_error_;
  auto host_transport =
      make_transport(pipe, true, host_channel.get(), worker->pid());
  ASSERT_NE(host_transport, nullptr);
  connect_host_to_worker(host_transport.get(), host_channel.get());
  ASSERT_TRUE(pump_until(
      [&] { return host_channel->state() == channel_state::connected; },
      std::chrono::milliseconds(5000), host_transport.get()))
      << "host{" << describe(host_channel.get(), host_transport.get())
      << "}";

  const auto sent = host_channel->send_request(
      "demo.echo", std::vector<std::uint8_t>{'1'});
  ASSERT_TRUE(sent.has_value()) << sent.error().to_string();
  ASSERT_TRUE(pump_until([&] { return !responses_.empty(); },
                         std::chrono::milliseconds(5000),
                         host_transport.get()));
  ASSERT_TRUE(responses_.front().second.has_value());

  // Kill the worker for real (TerminateProcess, exit code 1).
  worker->terminate();
  const auto exit1 =
      worker->wait_for_exit(std::chrono::milliseconds(5000));
  ASSERT_TRUE(exit1.has_value()) << exit1.error().to_string();
  EXPECT_EQ(exit1.value(), 1U);

  // The host detects the break and enters reconnecting.
  ASSERT_TRUE(pump_until(
      [&] {
        return host_channel->state() == channel_state::reconnecting;
      },
      std::chrono::milliseconds(5000), host_transport.get()))
      << "host{" << describe(host_channel.get(), host_transport.get())
      << "}";

  // Relaunch on the same pipe (the server instance survived the
  // disconnect — connect_server reuses it) and serve again. The new
  // worker has a NEW pid: re-bind it before reconnecting, so the PID
  // check stays enforced for the new worker too.
  responses_.clear();
  auto worker2 = launch_worker(pipe, token, job.get());
  ASSERT_NE(worker2, nullptr) << launch_error_;
  ASSERT_NE(worker2->pid(), worker->pid());
  host_transport->set_expected_peer_pid(worker2->pid());
  connect_host_to_worker(host_transport.get(), host_channel.get());
  ASSERT_TRUE(pump_until(
      [&] { return host_channel->state() == channel_state::connected; },
      std::chrono::milliseconds(5000), host_transport.get()))
      << "host{" << describe(host_channel.get(), host_transport.get())
      << "}";
  const auto sent2 = host_channel->send_request(
      "demo.echo", std::vector<std::uint8_t>{'2'});
  ASSERT_TRUE(sent2.has_value()) << sent2.error().to_string();
  ASSERT_TRUE(pump_until([&] { return !responses_.empty(); },
                         std::chrono::milliseconds(5000),
                         host_transport.get()));
  ASSERT_EQ(responses_.size(), 1U);
  ASSERT_TRUE(responses_.front().second.has_value());
  EXPECT_EQ(responses_.front().second.value().payload,
            (std::vector<std::uint8_t>{'2'}));

  // Clean shutdown of the replacement worker (no orphan left).
  responses_.clear();
  const auto shut = host_channel->send_request("demo.shutdown", {});
  ASSERT_TRUE(shut.has_value()) << shut.error().to_string();
  // Pump so the request is written and the "bye" response returns
  // (send_request only queues; pump() writes).
  ASSERT_TRUE(pump_until([&] { return !responses_.empty(); },
                         std::chrono::milliseconds(5000),
                         host_transport.get()))
      << "host{" << describe(host_channel.get(), host_transport.get())
      << "}";
  ASSERT_TRUE(responses_.front().second.has_value());
  const auto exit2 =
      worker2->wait_for_exit(std::chrono::milliseconds(5000));
  ASSERT_TRUE(exit2.has_value()) << exit2.error().to_string();
  EXPECT_EQ(exit2.value(), 0U);
  EXPECT_FALSE(worker2->is_running());
}

// Scenario 3a — connection timeout: no server listens at all, the
// client fails with kIpcTimeout (not a hang, not a transport error).
TEST_F(IpcTransportTest, ConnectTimeout) {
  const std::string pipe = unique_pipe_name();
  auto tokens = std::make_shared<deterministic_token_source>(
      deterministic_token_source::default_token());
  auto channel = make_channel(role::worker, tokens, ignore_responses(),
                              nullptr);
  ASSERT_NE(channel, nullptr);
  // The host PID is bound (the check is mandatory) — the timeout here
  // is about no server listening, not the PID.
  auto transport = make_transport(pipe, false, channel.get(),
                                  std::nullopt, self_pid(),
                                  std::chrono::milliseconds(200));
  ASSERT_NE(transport, nullptr);
  const auto connected = transport->connect();
  ASSERT_FALSE(connected.has_value());
  EXPECT_EQ(connected.error().code, qcore::ipc::errors::kIpcTimeout);
}

// Scenario 3b — request timeout over a real pipe: the worker answers
// demo.delay after 300 ms, the host's request timeout is 100 ms.
// Pure-logic part already covered by ChannelRequest.Timeout; this
// proves the timeout fires end to end, the late response is dropped,
// and the channel STAYS connected (a later echo works).
TEST_F(IpcTransportTest, RequestTimeoutOverPipe) {
  const std::string pipe = unique_pipe_name();
  auto tokens = std::make_shared<deterministic_token_source>(
      deterministic_token_source::default_token());
  auto host_channel = make_channel(role::worker, tokens,
                                   capture_responses(), nullptr,
                                   std::nullopt,
                                   std::chrono::milliseconds(100));
  ASSERT_NE(host_channel, nullptr);
  auto worker_channel = make_channel(role::host, tokens,
                                     ignore_responses(), &worker_router_);
  ASSERT_NE(worker_channel, nullptr);
  auto host_transport =
      make_transport(pipe, true, host_channel.get(), self_pid());
  ASSERT_NE(host_transport, nullptr);
  auto worker_transport =
      make_transport(pipe, false, worker_channel.get(), std::nullopt,
                     self_pid());
  ASSERT_NE(worker_transport, nullptr);

  connect_pair(host_transport.get(), host_channel.get(),
               worker_transport.get(), worker_channel.get());
  ASSERT_TRUE(pump_until(
      [&] {
        return host_channel->state() == channel_state::connected &&
               worker_channel->state() == channel_state::connected;
      },
      std::chrono::milliseconds(5000), host_transport.get(),
      worker_transport.get()))
      << "host{" << describe(host_channel.get(), host_transport.get())
      << "} worker{"
      << describe(worker_channel.get(), worker_transport.get()) << "}";

  const auto sent = host_channel->send_request(
      "demo.delay", std::vector<std::uint8_t>{'x'});
  ASSERT_TRUE(sent.has_value()) << sent.error().to_string();
  ASSERT_TRUE(pump_until([&] { return !responses_.empty(); },
                         std::chrono::milliseconds(5000),
                         host_transport.get(), worker_transport.get()));
  ASSERT_EQ(responses_.size(), 1U);
  const auto& outcome = responses_.front().second;
  ASSERT_FALSE(outcome.has_value());
  EXPECT_EQ(outcome.error().code, qcore::ipc::errors::kIpcTimeout);
  EXPECT_EQ(host_channel->state(), channel_state::connected);

  // The channel survives: a later echo works (the late demo.delay
  // response was dropped as an unknown id, not a protocol violation).
  responses_.clear();
  const auto echo = host_channel->send_request(
      "demo.echo", std::vector<std::uint8_t>{'y'});
  ASSERT_TRUE(echo.has_value()) << echo.error().to_string();
  ASSERT_TRUE(pump_until([&] { return !responses_.empty(); },
                         std::chrono::milliseconds(5000),
                         host_transport.get(), worker_transport.get()));
  ASSERT_EQ(responses_.size(), 1U);
  ASSERT_TRUE(responses_.front().second.has_value());
}

// Scenario 4 — disconnect + reconnection (in-process pair): the
// worker drops its pipe handle; both channels enter reconnecting;
// the pair re-rendezvous and echo works again. Pure-logic part
// already covered by ChannelReconnect.HappyPath / CrashLoopStop;
// this proves the transport re-listen + client reconnect over a
// real pipe.
TEST_F(IpcTransportTest, DisconnectAndReconnect) {
  const std::string pipe = unique_pipe_name();
  auto tokens = std::make_shared<deterministic_token_source>(
      deterministic_token_source::default_token());
  auto host_channel = make_channel(role::worker, tokens,
                                   capture_responses(), nullptr);
  ASSERT_NE(host_channel, nullptr);
  auto worker_channel = make_channel(role::host, tokens,
                                     ignore_responses(), &worker_router_);
  ASSERT_NE(worker_channel, nullptr);
  auto host_transport =
      make_transport(pipe, true, host_channel.get(), self_pid());
  ASSERT_NE(host_transport, nullptr);
  auto worker_transport =
      make_transport(pipe, false, worker_channel.get(), std::nullopt,
                     self_pid());
  ASSERT_NE(worker_transport, nullptr);

  connect_pair(host_transport.get(), host_channel.get(),
               worker_transport.get(), worker_channel.get());
  ASSERT_TRUE(pump_until(
      [&] {
        return host_channel->state() == channel_state::connected &&
               worker_channel->state() == channel_state::connected;
      },
      std::chrono::milliseconds(5000), host_transport.get(),
      worker_transport.get()))
      << "host{" << describe(host_channel.get(), host_transport.get())
      << "} worker{"
      << describe(worker_channel.get(), worker_transport.get()) << "}";

  worker_transport->disconnect();
  ASSERT_TRUE(pump_until(
      [&] {
        return host_channel->state() == channel_state::reconnecting &&
               worker_channel->state() == channel_state::reconnecting;
      },
      std::chrono::milliseconds(5000), host_transport.get(),
      worker_transport.get()));

  connect_pair(host_transport.get(), host_channel.get(),
               worker_transport.get(), worker_channel.get());
  ASSERT_TRUE(pump_until(
      [&] {
        return host_channel->state() == channel_state::connected &&
               worker_channel->state() == channel_state::connected;
      },
      std::chrono::milliseconds(5000), host_transport.get(),
      worker_transport.get()));

  const auto sent = host_channel->send_request(
      "demo.echo", std::vector<std::uint8_t>{'z'});
  ASSERT_TRUE(sent.has_value()) << sent.error().to_string();
  ASSERT_TRUE(pump_until([&] { return !responses_.empty(); },
                         std::chrono::milliseconds(5000),
                         host_transport.get(), worker_transport.get()));
  ASSERT_EQ(responses_.size(), 1U);
  ASSERT_TRUE(responses_.front().second.has_value());
}

// D-03 prevention, test 1: the worker side goes silent (stops
// pumping, so no heartbeats reach the host). The host channel
// counts misses, enters reconnecting, and the host transport
// must drop the pipe in the same pump — is_connected() false —
// returning ok() (a teardown is not an error). Before the fix
// is_connected() stayed true forever and the worker's reconnect
// guard never fired.
TEST_F(IpcTransportTest, SilentPeerHeartbeatMissTearsDownTransport) {
  qcore::ipc::timeout_policy timeouts;
  timeouts.heartbeat_interval = std::chrono::milliseconds(100);
  timeouts.heartbeat_miss_threshold = 2;
  timeouts.handshake_timeout = std::chrono::milliseconds(2000);
  timeouts.request_timeout = std::chrono::milliseconds(5000);
  timeouts.reconnect_base_delay = std::chrono::milliseconds(100);
  timeouts.reconnect_max_attempts = 5;
  timeouts.reconnect_stability_period = std::chrono::milliseconds(0);

  const std::string pipe = unique_pipe_name();
  auto tokens = std::make_shared<deterministic_token_source>(
      deterministic_token_source::default_token());
  auto host_channel = make_channel(role::worker, tokens,
                                   capture_responses(), nullptr,
                                   std::nullopt,
                                   std::chrono::milliseconds(5000),
                                   timeouts);
  ASSERT_NE(host_channel, nullptr);
  auto worker_channel = make_channel(role::host, tokens,
                                     ignore_responses(), &worker_router_,
                                     std::nullopt,
                                     std::chrono::milliseconds(5000),
                                     timeouts);
  ASSERT_NE(worker_channel, nullptr);
  auto host_transport =
      make_transport(pipe, true, host_channel.get(), self_pid());
  ASSERT_NE(host_transport, nullptr);
  auto worker_transport =
      make_transport(pipe, false, worker_channel.get(), std::nullopt,
                     self_pid());
  ASSERT_NE(worker_transport, nullptr);

  connect_pair(host_transport.get(), host_channel.get(),
               worker_transport.get(), worker_channel.get());
  ASSERT_TRUE(pump_until(
      [&] {
        return host_channel->state() == channel_state::connected &&
               worker_channel->state() == channel_state::connected;
      },
      std::chrono::milliseconds(5000), host_transport.get(),
      worker_transport.get()));

  // Silence from the worker: pump only the host transport.
  qcore::result<void> last_pump = qcore::result<void>::ok();
  const auto silence_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < silence_deadline) {
    last_pump = host_transport->pump();
    if (host_channel->state() == channel_state::reconnecting &&
        !host_transport->is_connected()) {
      break;
    }
  }
  ASSERT_EQ(host_channel->state(), channel_state::reconnecting)
      << "host{" << describe(host_channel.get(), host_transport.get())
      << "}";
  ASSERT_FALSE(host_transport->is_connected())
      << "host{" << describe(host_channel.get(), host_transport.get())
      << "}";
  ASSERT_TRUE(last_pump.has_value())
      << "teardown pump must be ok, got: " << last_pump.error().to_string();

  // ~300 ms more of host-only pumping: still ok, still down.
  const auto hold_deadline =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
  while (std::chrono::steady_clock::now() < hold_deadline) {
    const auto pumped = host_transport->pump();
    ASSERT_TRUE(pumped.has_value())
        << "idle pump after teardown must stay ok: "
        << pumped.error().to_string();
    ASSERT_FALSE(host_transport->is_connected());
  }

  // Both sides settle into reconnecting with transports down,
  // then a reconnect completes and a request round-trips.
  ASSERT_TRUE(pump_until(
      [&] {
        return host_channel->state() == channel_state::reconnecting &&
               worker_channel->state() == channel_state::reconnecting &&
               !host_transport->is_connected() &&
               !worker_transport->is_connected();
      },
      std::chrono::milliseconds(5000), host_transport.get(),
      worker_transport.get()));
  connect_pair(host_transport.get(), host_channel.get(),
               worker_transport.get(), worker_channel.get());
  ASSERT_TRUE(pump_until(
      [&] {
        return host_channel->state() == channel_state::connected &&
               worker_channel->state() == channel_state::connected;
      },
      std::chrono::milliseconds(5000), host_transport.get(),
      worker_transport.get()));
  const auto sent = host_channel->send_request(
      "demo.echo", std::vector<std::uint8_t>{'z'});
  ASSERT_TRUE(sent.has_value()) << sent.error().to_string();
  ASSERT_TRUE(pump_until([&] { return !responses_.empty(); },
                         std::chrono::milliseconds(5000),
                         host_transport.get(), worker_transport.get()));
  ASSERT_EQ(responses_.size(), 1U);
  ASSERT_TRUE(responses_.front().second.has_value());
  EXPECT_EQ(responses_.front().second.value().payload,
            (std::vector<std::uint8_t>{'z'}));
}

// D-03 prevention, test 2: the server disconnects its pipe
// instance; the client's next I/O completion reports an error
// and the client transport must tear down (is_connected() false,
// channel reconnecting) instead of repeating the same error on
// every pump while claiming to be connected. The pump error
// text is captured into the failure message so CI records which
// Win32 code arrived (BROKEN_PIPE/NO_DATA were already mapped;
// any other code exercises the new teardown branch).
TEST_F(IpcTransportTest, ServerDisconnectTearsDownClientOnIoError) {
  const std::string pipe = unique_pipe_name();
  auto tokens = std::make_shared<deterministic_token_source>(
      deterministic_token_source::default_token());
  auto host_channel = make_channel(role::worker, tokens,
                                   capture_responses(), nullptr);
  ASSERT_NE(host_channel, nullptr);
  auto worker_channel = make_channel(role::host, tokens,
                                     ignore_responses(), &worker_router_);
  ASSERT_NE(worker_channel, nullptr);
  auto host_transport =
      make_transport(pipe, true, host_channel.get(), self_pid());
  ASSERT_NE(host_transport, nullptr);
  auto worker_transport =
      make_transport(pipe, false, worker_channel.get(), std::nullopt,
                     self_pid());
  ASSERT_NE(worker_transport, nullptr);

  connect_pair(host_transport.get(), host_channel.get(),
               worker_transport.get(), worker_channel.get());
  ASSERT_TRUE(pump_until(
      [&] {
        return host_channel->state() == channel_state::connected &&
               worker_channel->state() == channel_state::connected;
      },
      std::chrono::milliseconds(5000), host_transport.get(),
      worker_transport.get()));

  host_transport->disconnect();

  std::string last_error;
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (std::chrono::steady_clock::now() < deadline) {
    const auto pumped = worker_transport->pump();
    if (!pumped.has_value()) {
      last_error = pumped.error().to_string();
    }
    if (!worker_transport->is_connected() &&
        worker_channel->state() == channel_state::reconnecting) {
      break;
    }
  }
  ASSERT_FALSE(worker_transport->is_connected())
      << "last pump error: " << last_error << " worker{"
      << describe(worker_channel.get(), worker_transport.get()) << "}";
  ASSERT_EQ(worker_channel->state(), channel_state::reconnecting)
      << "last pump error: " << last_error;

  connect_pair(host_transport.get(), host_channel.get(),
               worker_transport.get(), worker_channel.get());
  ASSERT_TRUE(pump_until(
      [&] {
        return host_channel->state() == channel_state::connected &&
               worker_channel->state() == channel_state::connected;
      },
      std::chrono::milliseconds(5000), host_transport.get(),
      worker_transport.get()));
  const auto sent = host_channel->send_request(
      "demo.echo", std::vector<std::uint8_t>{'z'});
  ASSERT_TRUE(sent.has_value()) << sent.error().to_string();
  ASSERT_TRUE(pump_until([&] { return !responses_.empty(); },
                         std::chrono::milliseconds(5000),
                         host_transport.get(), worker_transport.get()));
  ASSERT_EQ(responses_.size(), 1U);
  ASSERT_TRUE(responses_.front().second.has_value());
}

// Scenario 5a — malformed message over a real pipe: a bare client
// (no transport, no channel) writes garbage bytes; the host channel
// closes on the frame violation. Pure-logic part already covered by
// FramingStrict.BadMagic; this proves the transport surfaces it and
// the channel closes instead of trusting the stream.
TEST_F(IpcTransportTest, MalformedMessageClosesChannel) {
  const std::string pipe = unique_pipe_name();
  auto tokens = std::make_shared<deterministic_token_source>(
      deterministic_token_source::default_token());
  auto host_channel = make_channel(role::worker, tokens,
                                   capture_responses(), nullptr);
  ASSERT_NE(host_channel, nullptr);
  auto host_transport = make_transport(
      pipe, true, host_channel.get(),
      static_cast<std::uint32_t>(::GetCurrentProcessId()));
  ASSERT_NE(host_transport, nullptr);

  std::atomic<bool> listener_done{false};
  std::thread listener([&] {
    const auto connected = host_transport->connect();
    (void)connected;  // the rogue client has no handshake to answer
    listener_done.store(true);
  });
  const bool written = rogue_write(
      pipe, std::vector<std::uint8_t>{0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x01,
                                      0x02, 0x03},
      listener_done);
  listener.join();
  ASSERT_TRUE(written);
  ASSERT_TRUE(pump_until(
      [&] { return host_channel->state() == channel_state::closed; },
      std::chrono::milliseconds(5000), host_transport.get()));
}

// Scenario 5b — oversized message over a real pipe: a bare client
// writes a length prefix of 0xFFFFFFFF (far above the 1 MiB default
// max frame); the decoder rejects it on the prefix alone and the
// channel closes. Pure-logic part already covered by
// FramingLimits.OversizeFeedFailsOnPrefixAlone.
TEST_F(IpcTransportTest, OversizedMessageRejected) {
  const std::string pipe = unique_pipe_name();
  auto tokens = std::make_shared<deterministic_token_source>(
      deterministic_token_source::default_token());
  auto host_channel = make_channel(role::worker, tokens,
                                   capture_responses(), nullptr);
  ASSERT_NE(host_channel, nullptr);
  auto host_transport = make_transport(
      pipe, true, host_channel.get(),
      static_cast<std::uint32_t>(::GetCurrentProcessId()));
  ASSERT_NE(host_transport, nullptr);

  std::atomic<bool> listener_done{false};
  std::thread listener([&] {
    const auto connected = host_transport->connect();
    (void)connected;
    listener_done.store(true);
  });
  const bool written = rogue_write(
      pipe, std::vector<std::uint8_t>{0xFF, 0xFF, 0xFF, 0xFF},
      listener_done);
  listener.join();
  ASSERT_TRUE(written);
  ASSERT_TRUE(pump_until(
      [&] { return host_channel->state() == channel_state::closed; },
      std::chrono::milliseconds(5000), host_transport.get()));
}

// Scenario 6a — unauthorized request, invalid token: both ends use
// a different token, so each side's handshake validation fails and
// BOTH channels close. Pure-logic part already covered by
// ChannelHandshake.InvalidTokenClosesChannel; this proves the token
// comparison happens over the real pipe, not just in a unit harness.
TEST_F(IpcTransportTest, WrongTokenRejected) {
  const std::string pipe = unique_pipe_name();
  auto host_tokens = std::make_shared<deterministic_token_source>(
      deterministic_token_source::default_token());
  session_token wrong{};
  wrong.fill(static_cast<std::uint8_t>(0xAA));
  auto worker_tokens =
      std::make_shared<deterministic_token_source>(wrong);
  auto host_channel = make_channel(role::worker, host_tokens,
                                   capture_responses(), nullptr);
  ASSERT_NE(host_channel, nullptr);
  auto worker_channel = make_channel(role::host, worker_tokens,
                                     ignore_responses(), &worker_router_);
  ASSERT_NE(worker_channel, nullptr);
  auto host_transport =
      make_transport(pipe, true, host_channel.get(), self_pid());
  ASSERT_NE(host_transport, nullptr);
  auto worker_transport =
      make_transport(pipe, false, worker_channel.get(), std::nullopt,
                     self_pid());
  ASSERT_NE(worker_transport, nullptr);

  connect_pair(host_transport.get(), host_channel.get(),
               worker_transport.get(), worker_channel.get());
  ASSERT_TRUE(pump_until(
      [&] {
        return host_channel->state() == channel_state::closed &&
               worker_channel->state() == channel_state::closed;
      },
      std::chrono::milliseconds(5000), host_transport.get(),
      worker_transport.get()))
      << "host{" << describe(host_channel.get(), host_transport.get())
      << "} worker{"
      << describe(worker_channel.get(), worker_transport.get()) << "}";
}

// Scenario 6b — unauthorized request, PID mismatch (both directions):
// (a) the server expects a pid that is not the connecting client's —
// connect() fails with kIpcPeerMismatch AND the pipe keeps listening
// (a second client gets the same rejection, not a transport error);
// (b) the client expects a host pid that is not the server's —
// connect() fails with kIpcPeerMismatch on the client side.
// Only the rejecting end's error code is deterministic and asserted:
// the other end's connect() result is racy by design (the rejecter
// can disconnect before the peer queries the pid, win32=233), so the
// peer may fail or succeed. Pure-logic part already covered by
// ChannelPid.ValidatePeerPid.
TEST_F(IpcTransportTest, PidMismatchRejected) {
  // (a) Server-side: expected pid is the test process pid + 1.
  const std::string pipe_a = unique_pipe_name();
  auto tokens_a = std::make_shared<deterministic_token_source>(
      deterministic_token_source::default_token());
  auto host_channel_a = make_channel(role::worker, tokens_a,
                                     capture_responses(), nullptr);
  ASSERT_NE(host_channel_a, nullptr);
  const std::uint32_t wrong_pid =
      static_cast<std::uint32_t>(::GetCurrentProcessId()) + 1U;
  auto host_transport_a = make_transport(pipe_a, true,
                                         host_channel_a.get(), wrong_pid);
  ASSERT_NE(host_transport_a, nullptr);
  for (int attempt = 0; attempt < 2; ++attempt) {
    auto client_tokens = std::make_shared<deterministic_token_source>(
        deterministic_token_source::default_token());
    auto client_channel_a =
        make_channel(role::host, client_tokens, ignore_responses(),
                     &worker_router_);
    ASSERT_NE(client_channel_a, nullptr);
    auto client_transport_a = make_transport(
        pipe_a, false, client_channel_a.get(), std::nullopt, self_pid());
    ASSERT_NE(client_transport_a, nullptr);
    std::thread client_thread([&] {
      const auto connected = client_transport_a->connect();
      (void)connected;  // may fail with 233 if the server already rejected
    });
    const auto server_connected = host_transport_a->connect();
    client_thread.join();
    ASSERT_FALSE(server_connected.has_value());
    EXPECT_EQ(server_connected.error().code,
              qcore::ipc::errors::kIpcPeerMismatch);
    // The client's own connect() may fail (the server can reject and
    // disconnect before the client queries the server pid) or succeed:
    // only the server-side rejection is deterministic and asserted above.
  }

  // (b) Client-side: the server expects the test process pid (the
  // client IS this process, so the server-side check passes) and the
  // client expects the wrong host pid.
  const std::string pipe_b = unique_pipe_name();
  auto tokens_b = std::make_shared<deterministic_token_source>(
      deterministic_token_source::default_token());
  auto host_channel_b = make_channel(role::worker, tokens_b,
                                     capture_responses(), nullptr);
  ASSERT_NE(host_channel_b, nullptr);
  auto host_transport_b =
      make_transport(pipe_b, true, host_channel_b.get(), self_pid());
  ASSERT_NE(host_transport_b, nullptr);
  auto client_channel_b = make_channel(role::host, tokens_b,
                                       ignore_responses(), &worker_router_);
  ASSERT_NE(client_channel_b, nullptr);
  auto client_transport_b = make_transport(
      pipe_b, false, client_channel_b.get(), std::nullopt, wrong_pid);
  ASSERT_NE(client_transport_b, nullptr);
  bool server_connected = false;
  std::string server_error;
  bool server_rejected_as_mismatch = false;
  std::thread server_thread([&] {
    const auto connected = host_transport_b->connect();
    server_connected = connected.has_value();
    if (!connected.has_value()) {
      server_error = connected.error().to_string();
      server_rejected_as_mismatch =
          connected.error().code == qcore::ipc::errors::kIpcPeerMismatch;
    }
  });
  const auto client_connected = client_transport_b->connect();
  server_thread.join();
  ASSERT_FALSE(client_connected.has_value());
  EXPECT_EQ(client_connected.error().code,
            qcore::ipc::errors::kIpcPeerMismatch);
  // The server must not have rejected the client as a PID mismatch.
  // It may have lost the race against the client closing its end
  // after the client's own (expected) mismatch, so "connected" is not
  // required: only the absence of kIpcPeerMismatch.
  EXPECT_FALSE(server_rejected_as_mismatch) << server_error;
}

// Scenario 6c — mandatory PID check: connect() rejects a missing PID
// before touching the pipe — server side requires expected_peer_pid,
// client side requires expected_host_pid — with kInvalidArgument
// (a configuration error, not a transport failure: no peer was
// contacted). Binding the PID via the setter makes the next connect()
// proceed past the check (it then fails on the missing peer, not the
// config — and the server-side timeout exercises the CancelIoEx reap
// path in connect_server). The client part uses a FRESH pipe name
// with no server: the server transport above still owns an instance
// of `pipe`, so a client on that name would connect instead of
// timing out.
TEST_F(IpcTransportTest, MissingPidRejected) {
  const std::string pipe = unique_pipe_name();
  auto tokens = std::make_shared<deterministic_token_source>(
      deterministic_token_source::default_token());
  auto server_channel = make_channel(role::worker, tokens,
                                     capture_responses(), nullptr);
  ASSERT_NE(server_channel, nullptr);
  auto server_transport = make_transport(
      pipe, true, server_channel.get(), std::nullopt, std::nullopt,
      std::chrono::milliseconds(200));
  ASSERT_NE(server_transport, nullptr);
  const auto server_connected = server_transport->connect();
  ASSERT_FALSE(server_connected.has_value());
  EXPECT_EQ(server_connected.error().code, qcore::errors::kInvalidArgument);

  auto client_channel = make_channel(role::host, tokens,
                                     ignore_responses(), &worker_router_);
  ASSERT_NE(client_channel, nullptr);
  auto client_transport = make_transport(
      pipe, false, client_channel.get(), std::nullopt, std::nullopt,
      std::chrono::milliseconds(200));
  ASSERT_NE(client_transport, nullptr);
  const auto client_connected = client_transport->connect();
  ASSERT_FALSE(client_connected.has_value());
  EXPECT_EQ(client_connected.error().code, qcore::errors::kInvalidArgument);

  const std::uint32_t self = self_pid();
  ASSERT_TRUE(server_transport->set_expected_peer_pid(self).has_value());
  const auto server_waited = server_transport->connect();
  ASSERT_FALSE(server_waited.has_value());
  EXPECT_EQ(server_waited.error().code, qcore::ipc::errors::kIpcTimeout);
  ASSERT_TRUE(client_transport->set_expected_host_pid(self).has_value());
  // A client with no listening server must time out on the PID-bound path.
  // Use a FRESH pipe name: the server transport above still owns an instance
  // of `pipe`, so a client on that name would connect.
  auto lonely_client_channel = make_channel(
      role::host, tokens, ignore_responses(), &worker_router_);
  ASSERT_NE(lonely_client_channel, nullptr);
  auto lonely_client = make_transport(
      unique_pipe_name(), false, lonely_client_channel.get(),
      std::nullopt, self, std::chrono::milliseconds(200));
  ASSERT_NE(lonely_client, nullptr);
  const auto client_waited = lonely_client->connect();
  ASSERT_FALSE(client_waited.has_value());
  EXPECT_EQ(client_waited.error().code, qcore::ipc::errors::kIpcTimeout);
}

// Scenario 7a — host closes, workers terminated cleanly, no orphans
// (graceful path): the host sends demo.shutdown, the worker flushes
// its "bye" response and exits 0. The worker runs in a Job Object
// with the host's pid check enabled (expected_peer_pid), so this
// also proves the happy-path PID validation end to end.
TEST_F(IpcTransportTest, GracefulShutdownNoOrphans) {
  const std::string pipe = unique_pipe_name();
  const session_token token =
      deterministic_token_source::default_token();
  auto tokens =
      std::make_shared<deterministic_token_source>(token);
  auto host_channel = make_channel(role::worker, tokens,
                                   capture_responses(), nullptr);
  ASSERT_NE(host_channel, nullptr);

  auto job_made = job_object::create();
  ASSERT_TRUE(job_made.has_value()) << job_made.error().to_string();
  auto job = std::move(job_made).take_value();

  auto worker = launch_worker(pipe, token, job.get());
  ASSERT_NE(worker, nullptr) << launch_error_;
  auto host_transport = make_transport(pipe, true, host_channel.get(),
                                       worker->pid());
  ASSERT_NE(host_transport, nullptr);

  connect_host_to_worker(host_transport.get(), host_channel.get());
  ASSERT_TRUE(pump_until(
      [&] { return host_channel->state() == channel_state::connected; },
      std::chrono::milliseconds(5000), host_transport.get()));

  const auto sent = host_channel->send_request(
      "demo.echo", std::vector<std::uint8_t>{'h', 'i'});
  ASSERT_TRUE(sent.has_value()) << sent.error().to_string();
  ASSERT_TRUE(pump_until([&] { return !responses_.empty(); },
                         std::chrono::milliseconds(5000),
                         host_transport.get()));
  ASSERT_TRUE(responses_.front().second.has_value());

  responses_.clear();
  const auto shut = host_channel->send_request("demo.shutdown", {});
  ASSERT_TRUE(shut.has_value()) << shut.error().to_string();
  ASSERT_TRUE(pump_until([&] { return !responses_.empty(); },
                         std::chrono::milliseconds(5000),
                         host_transport.get()));
  ASSERT_EQ(responses_.size(), 1U);
  ASSERT_TRUE(responses_.front().second.has_value());
  EXPECT_EQ(responses_.front().second.value().payload,
            (std::vector<std::uint8_t>{'b', 'y', 'e'}));

  const auto exit = worker->wait_for_exit(std::chrono::milliseconds(5000));
  ASSERT_TRUE(exit.has_value()) << exit.error().to_string();
  EXPECT_EQ(exit.value(), 0U);
  EXPECT_FALSE(worker->is_running());
}

// Scenario 7b — host closes, workers terminated cleanly, no orphans
// (forced path): closing the Job Object kills the worker
// (JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE). A launch failure FAILS this
// test (defect sweep CI-03): the GTEST_SKIP gate allows zero skips,
// and a runner that forbids job assignment must surface as a visible
// failure to investigate, never as a silently skipped test.
TEST_F(IpcTransportTest, JobKillOnClose) {
  const std::string pipe = unique_pipe_name();
  const session_token token =
      deterministic_token_source::default_token();
  auto tokens =
      std::make_shared<deterministic_token_source>(token);
  auto host_channel = make_channel(role::worker, tokens,
                                   capture_responses(), nullptr);
  ASSERT_NE(host_channel, nullptr);

  auto job_made = job_object::create();
  ASSERT_TRUE(job_made.has_value()) << job_made.error().to_string();
  auto job = std::move(job_made).take_value();

  auto worker = launch_worker(pipe, token, job.get());
  if (worker == nullptr) {
    FAIL() << "worker launch failed (nested job on this runner?): "
           << launch_error_;
  }
  auto host_transport = make_transport(pipe, true, host_channel.get(),
                                       worker->pid());
  ASSERT_NE(host_transport, nullptr);

  connect_host_to_worker(host_transport.get(), host_channel.get());
  ASSERT_TRUE(pump_until(
      [&] { return host_channel->state() == channel_state::connected; },
      std::chrono::milliseconds(5000), host_transport.get()));

  const auto sent = host_channel->send_request(
      "demo.echo", std::vector<std::uint8_t>{'k'});
  ASSERT_TRUE(sent.has_value()) << sent.error().to_string();
  ASSERT_TRUE(pump_until([&] { return !responses_.empty(); },
                         std::chrono::milliseconds(5000),
                         host_transport.get()));
  ASSERT_TRUE(responses_.front().second.has_value());

  // Closing the last handle to the job terminates the worker.
  job->close();
  const auto exit = worker->wait_for_exit(std::chrono::milliseconds(5000));
  ASSERT_TRUE(exit.has_value())
      << "worker survived the job close — orphan risk";
  EXPECT_FALSE(worker->is_running());
}

// Scenario 8 (PR D item 5) — worker launched WITHOUT
// QASSIMZ_IPC_HOST_PID: the worker must fail startup (exit 1)
// instead of connecting to any pipe server (fail closed). The
// behaviour shipped with Step 2; this is its dedicated test. The
// pipe never gets a server — the worker exits before connecting.
TEST_F(IpcTransportTest, WorkerMissingHostPidExitsOne) {
  // The child inherits this process's environment plus env_extra;
  // the omission below is only meaningful if the variable is absent
  // here too.
  ::SetLastError(0);
  const DWORD probe =
      ::GetEnvironmentVariableW(L"QASSIMZ_IPC_HOST_PID", nullptr, 0);
  ASSERT_EQ(probe, 0U);
  ASSERT_EQ(::GetLastError(),
            static_cast<DWORD>(ERROR_ENVVAR_NOT_FOUND))
      << "QASSIMZ_IPC_HOST_PID is set in the test environment — "
         "the missing-PID case cannot be exercised";

  const session_token token =
      deterministic_token_source::default_token();
  auto worker = launch_worker_with_host_pid(unique_pipe_name(), token,
                                            nullptr, std::nullopt);
  ASSERT_NE(worker, nullptr) << launch_error_;
  const auto exit = worker->wait_for_exit(std::chrono::milliseconds(5000));
  ASSERT_TRUE(exit.has_value())
      << "worker without QASSIMZ_IPC_HOST_PID did not exit";
  EXPECT_EQ(exit.value(), 1U);
  EXPECT_FALSE(worker->is_running());
}

// Scenario 8b (PR D item 5) — worker launched with an INVALID
// QASSIMZ_IPC_HOST_PID: every malformed value exits 1. The cases
// pin the parser's strictness (std::from_chars, whole-string,
// non-zero): empty, non-decimal, trailing junk, zero, negative,
// uint32 overflow, leading space, and an explicit plus sign.
TEST_F(IpcTransportTest, WorkerInvalidHostPidExitsOne) {
  const session_token token =
      deterministic_token_source::default_token();
  const std::vector<std::string> invalid_values = {
      "", "abc", "12x", "0", "-1", "4294967296", " 42", "+42"};
  for (const std::string& value : invalid_values) {
    auto worker = launch_worker_with_host_pid(unique_pipe_name(), token,
                                              nullptr, value);
    ASSERT_NE(worker, nullptr) << launch_error_;
    const auto exit =
        worker->wait_for_exit(std::chrono::milliseconds(5000));
    ASSERT_TRUE(exit.has_value())
        << "worker with QASSIMZ_IPC_HOST_PID=\"" << value
        << "\" did not exit";
    EXPECT_EQ(exit.value(), 1U)
        << "QASSIMZ_IPC_HOST_PID=\"" << value << "\"";
    EXPECT_FALSE(worker->is_running());
  }
}

// Scenario 9 (PR D item 7) — Arabic (non-Latin) pipe name through
// the full UTF-16 path: the name is built as UTF-8, the server
// creates the pipe via CreateNamedPipeW, child_process carries it
// on a wide CreateProcessW command line, the worker's wmain
// receives it as UTF-16 argv and converts back to UTF-8 for
// CreateFileW. A mangled hop fails the connect, so a green echo
// round-trip proves the name survived every conversion.
TEST_F(IpcTransportTest, ArabicPipeNameEchoRoundTrip) {
  const std::wstring wide_name =
      L"\\\\.\\pipe\\qassimz-ipc-test-" +
      std::to_wstring(::GetCurrentProcessId()) +
      L"-\u0627\u0644\u0627\u062e\u062a\u0628\u0627\u0631-" +
      std::to_wstring(pipe_counter_++);
  const auto pipe_utf8 = qcore::ipc::detail::wide_to_utf8(wide_name);
  ASSERT_TRUE(pipe_utf8.has_value()) << pipe_utf8.error().to_string();
  const std::string& pipe = pipe_utf8.value();

  const session_token token =
      deterministic_token_source::default_token();
  auto tokens =
      std::make_shared<deterministic_token_source>(token);
  auto host_channel = make_channel(role::worker, tokens,
                                   capture_responses(), nullptr);
  ASSERT_NE(host_channel, nullptr);

  auto job_made = job_object::create();
  ASSERT_TRUE(job_made.has_value()) << job_made.error().to_string();
  auto job = std::move(job_made).take_value();

  auto worker = launch_worker(pipe, token, job.get());
  ASSERT_NE(worker, nullptr) << launch_error_;
  auto host_transport = make_transport(pipe, true, host_channel.get(),
                                       worker->pid());
  ASSERT_NE(host_transport, nullptr);

  connect_host_to_worker(host_transport.get(), host_channel.get());
  ASSERT_TRUE(pump_until(
      [&] { return host_channel->state() == channel_state::connected; },
      std::chrono::milliseconds(5000), host_transport.get()))
      << "host{" << describe(host_channel.get(), host_transport.get())
      << "}";

  const auto sent = host_channel->send_request(
      "demo.echo", std::vector<std::uint8_t>{'h', 'i'});
  ASSERT_TRUE(sent.has_value()) << sent.error().to_string();
  ASSERT_TRUE(pump_until([&] { return !responses_.empty(); },
                         std::chrono::milliseconds(5000),
                         host_transport.get()));
  ASSERT_TRUE(responses_.front().second.has_value());
  EXPECT_EQ(responses_.front().second.value().payload,
            (std::vector<std::uint8_t>{'h', 'i'}));

  responses_.clear();
  const auto shut = host_channel->send_request("demo.shutdown", {});
  ASSERT_TRUE(shut.has_value()) << shut.error().to_string();
  ASSERT_TRUE(pump_until([&] { return !responses_.empty(); },
                         std::chrono::milliseconds(5000),
                         host_transport.get()));
  ASSERT_TRUE(responses_.front().second.has_value());

  const auto exit = worker->wait_for_exit(std::chrono::milliseconds(5000));
  ASSERT_TRUE(exit.has_value()) << exit.error().to_string();
  EXPECT_EQ(exit.value(), 0U);
  EXPECT_FALSE(worker->is_running());
}

// IPC-04 (defect sweep Commit 7): the not-found backoff sequence is
// pinned (25/50/100/200 ms, capped), and a client connect to a pipe
// that never appears still ends in kIpcTimeout at the deadline.
TEST_F(IpcTransportTest, ClientConnectBackoffOnNotFound) {
  using std::chrono::milliseconds;
  EXPECT_EQ(qcore::ipc::detail::client_not_found_backoff(0), milliseconds(25));
  EXPECT_EQ(qcore::ipc::detail::client_not_found_backoff(1), milliseconds(50));
  EXPECT_EQ(qcore::ipc::detail::client_not_found_backoff(2), milliseconds(100));
  EXPECT_EQ(qcore::ipc::detail::client_not_found_backoff(3), milliseconds(200));
  EXPECT_EQ(qcore::ipc::detail::client_not_found_backoff(9), milliseconds(200));

  const std::string pipe = unique_pipe_name();
  auto tokens = std::make_shared<deterministic_token_source>();
  auto client_channel = make_channel(role::host, tokens, capture_responses(),
                                     nullptr);
  ASSERT_NE(client_channel, nullptr);
  auto transport = make_transport(pipe, false, client_channel.get(),
                                  std::nullopt, self_pid(),
                                  milliseconds(400));
  ASSERT_NE(transport, nullptr);
  const auto started = std::chrono::steady_clock::now();
  const auto connected = transport->connect();
  const auto elapsed = std::chrono::duration_cast<milliseconds>(
      std::chrono::steady_clock::now() - started);
  ASSERT_FALSE(connected.has_value());
  EXPECT_EQ(connected.error().code, qcore::ipc::errors::kIpcTimeout);
  EXPECT_GE(elapsed, milliseconds(400));
  EXPECT_LT(elapsed, milliseconds(5000));
}

// IPC-08: the client CreateFileW flags pin identification-level
// impersonation (server may identify, never impersonate).
TEST_F(IpcTransportTest, ClientCreateFileFlagsPinSqos) {
  const DWORD flags = qcore::ipc::detail::client_create_file_flags();
  EXPECT_NE(flags & FILE_FLAG_OVERLAPPED, 0U);
  EXPECT_NE(flags & SECURITY_SQOS_PRESENT, 0U);
  // The impersonation-level field (bits 16-17) is exactly
  // IDENTIFICATION — not IMPERSONATION (0x20000) or DELEGATION
  // (0x30000), whose bit patterns overlap the level field.
  EXPECT_EQ(flags & 0x00030000U,
            static_cast<DWORD>(SECURITY_IDENTIFICATION));
}

// IPC-06: the job's limit flags read back hardened — kill-on-close
// and die-on-unhandled-exception set, breakaway never permitted.
TEST_F(IpcTransportTest, JobLimitFlagsHardened) {
  auto job_made = job_object::create();
  ASSERT_TRUE(job_made.has_value()) << job_made.error().to_string();
  auto job = std::move(job_made).take_value();
  const auto flags = job->limit_flags();
  ASSERT_TRUE(flags.has_value()) << flags.error().to_string();
  EXPECT_NE(flags.value() & JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE, 0U);
  EXPECT_NE(flags.value() & JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION, 0U);
  EXPECT_EQ(flags.value() & JOB_OBJECT_LIMIT_BREAKAWAY_OK, 0U);
  EXPECT_EQ(flags.value() & JOB_OBJECT_LIMIT_SILENT_BREAKAWAY_OK, 0U);
}

// IPC-07: assignment goes through the process handle. A worker
// launched into the job dies when the job closes (assignment via
// info.hProcess inside launch), and a null handle is rejected.
TEST_F(IpcTransportTest, JobAssignUsesProcessHandle) {
  const std::string pipe = unique_pipe_name();
  const session_token token = deterministic_token_source::default_token();
  auto job_made = job_object::create();
  ASSERT_TRUE(job_made.has_value()) << job_made.error().to_string();
  auto job = std::move(job_made).take_value();

  const auto null_assign = job->assign_process_handle(nullptr);
  ASSERT_FALSE(null_assign.has_value());
  EXPECT_EQ(null_assign.error().code, qcore::errors::kInvalidArgument);

  auto worker = launch_worker(pipe, token, job.get());
  ASSERT_NE(worker, nullptr) << launch_error_;
  EXPECT_TRUE(worker->is_running());
  job->close();
  const auto exit = worker->wait_for_exit(std::chrono::milliseconds(5000));
  ASSERT_TRUE(exit.has_value()) << exit.error().to_string();
  EXPECT_FALSE(worker->is_running());
}

// IPC-14 (defect sweep Commit 8): the unified DACL helper builds a
// DACL granting GENERIC_ALL to the current user SID only.
TEST_F(IpcTransportTest, UserOnlyDaclHelperBuildsCurrentUserDacl) {
  qcore::ipc::detail::user_only_security security;
  const auto built = qcore::ipc::detail::build_user_only_security(security);
  ASSERT_TRUE(built.has_value()) << built.error().to_string();
  BOOL dacl_present = FALSE;
  BOOL dacl_defaulted = FALSE;
  PACL dacl = nullptr;
  ASSERT_NE(::GetSecurityDescriptorDacl(&security.descriptor, &dacl_present,
                                        &dacl, &dacl_defaulted),
            FALSE);
  EXPECT_NE(dacl_present, FALSE);
  ASSERT_NE(dacl, nullptr);
  EXPECT_EQ(dacl->AceCount, 1U);
  LPVOID ace_ptr = nullptr;
  ASSERT_NE(::GetAce(dacl, 0, &ace_ptr), FALSE);
  if (ace_ptr == nullptr) {
    FAIL() << "GetAce succeeded but returned a null ACE pointer";
  }
  const auto* ace = static_cast<const ACCESS_ALLOWED_ACE*>(ace_ptr);
  EXPECT_EQ(ace->Mask, static_cast<DWORD>(GENERIC_ALL));
  const auto* ace_sid = reinterpret_cast<const SID*>(&ace->SidStart);
  EXPECT_NE(::EqualSid(const_cast<SID*>(ace_sid), security.sid_storage.data()),
            FALSE);
}

// IPC-15: argument quoting pins + env validation + explicit
// termination on close.
TEST_F(IpcTransportTest, ProcessArgsEscapingAndEnvValidation) {
  using qcore::ipc::detail::quote_windows_argument;
  EXPECT_EQ(quote_windows_argument(L"plain"), L"plain");
  EXPECT_EQ(quote_windows_argument(L"a b"), L"\"a b\"");
  EXPECT_EQ(quote_windows_argument(L""), L"\"\"");
  EXPECT_EQ(quote_windows_argument(L"a\"b"), L"\"a\\\"b\"");
  EXPECT_EQ(quote_windows_argument(L"C:\\dir with space\\"),
            L"\"C:\\dir with space\\\\\"");
  EXPECT_EQ(quote_windows_argument(L"a\\b"), L"a\\b");

  // Env validation: bad names / NUL values / duplicates rejected.
  const std::string pipe = unique_pipe_name();
  const session_token token = deterministic_token_source::default_token();
  child_process_options bad_name;
  bad_name.exe_path = worker_exe_path();
  bad_name.arguments_list = {pipe};
  bad_name.env_extra = {{"BAD=NAME", "x"}};
  const auto bad_name_res = child_process::launch(bad_name, nullptr);
  ASSERT_FALSE(bad_name_res.has_value());
  EXPECT_EQ(bad_name_res.error().code, qcore::errors::kInvalidArgument);

  child_process_options duplicate;
  duplicate.exe_path = worker_exe_path();
  duplicate.arguments_list = {pipe};
  duplicate.env_extra = {{"QASSIMZ_DUP", "1"}, {"qassimz_dup", "2"}};
  const auto dup_res = child_process::launch(duplicate, nullptr);
  ASSERT_FALSE(dup_res.has_value());
  EXPECT_EQ(dup_res.error().code, qcore::errors::kInvalidArgument);

  // arguments_list launches the real worker; close() terminates it
  // explicitly (no orphan left running).
  child_process_options listed;
  listed.exe_path = worker_exe_path();
  listed.arguments_list = {pipe};
  listed.env_extra = {
      {"QASSIMZ_IPC_TOKEN",
       qcore::ipc::detail::hex_encode(token.data(), token.size())},
      {"QASSIMZ_IPC_HOST_PID", std::to_string(::GetCurrentProcessId())}};
  auto launched = child_process::launch(listed, nullptr);
  ASSERT_TRUE(launched.has_value()) << launched.error().to_string();
  auto worker = std::move(launched).take_value();
  EXPECT_TRUE(worker->is_running());
  worker->close();
  EXPECT_FALSE(worker->is_running());
  const auto exit = worker->wait_for_exit(std::chrono::milliseconds(5000));
  EXPECT_FALSE(exit.has_value());  // handle closed by close()
}

}  // namespace

// D-11: PID 0 is not a pin. The setters reject it, connect() stays
// rejected on both roles, and construction with a 0 pin fails.
TEST_F(IpcTransportTest, ZeroPidRejected) {
  const std::string pipe = unique_pipe_name();
  auto tokens = std::make_shared<deterministic_token_source>(
      deterministic_token_source::default_token());
  auto server_channel = make_channel(role::worker, tokens,
                                     capture_responses(), nullptr);
  ASSERT_NE(server_channel, nullptr);
  auto server_transport = make_transport(
      pipe, true, server_channel.get(), std::nullopt, std::nullopt,
      std::chrono::milliseconds(200));
  ASSERT_NE(server_transport, nullptr);
  const auto server_set = server_transport->set_expected_peer_pid(0);
  ASSERT_FALSE(server_set.has_value());
  EXPECT_EQ(server_set.error().code, qcore::errors::kInvalidArgument);
  const auto server_connected = server_transport->connect();
  ASSERT_FALSE(server_connected.has_value());
  EXPECT_EQ(server_connected.error().code, qcore::errors::kInvalidArgument);

  auto client_channel = make_channel(role::host, tokens,
                                     ignore_responses(), &worker_router_);
  ASSERT_NE(client_channel, nullptr);
  auto client_transport = make_transport(
      pipe, false, client_channel.get(), std::nullopt, std::nullopt,
      std::chrono::milliseconds(200));
  ASSERT_NE(client_transport, nullptr);
  const auto client_set = client_transport->set_expected_host_pid(0);
  ASSERT_FALSE(client_set.has_value());
  EXPECT_EQ(client_set.error().code, qcore::errors::kInvalidArgument);
  const auto client_connected = client_transport->connect();
  ASSERT_FALSE(client_connected.has_value());
  EXPECT_EQ(client_connected.error().code, qcore::errors::kInvalidArgument);

  // Construction with a 0 pin is rejected outright.
  auto zero_channel = make_channel(role::worker, tokens,
                                   capture_responses(), nullptr);
  ASSERT_NE(zero_channel, nullptr);
  pipe_transport_options zero_options;
  zero_options.pipe_name = unique_pipe_name();
  zero_options.is_server = true;
  zero_options.expected_peer_pid = 0;
  const auto zero_created = named_pipe_transport::create(
      zero_options, zero_channel.get());
  ASSERT_FALSE(zero_created.has_value());
  EXPECT_EQ(zero_created.error().code, qcore::errors::kInvalidArgument);
}

// D-13 (covered by test, not verified: the Win32 instance-state
// semantics behind it were not run): a client that connects and
// closes before the server's connect() completes must not wedge
// the single pipe instance — a second client connects and the
// handshake succeeds.
TEST_F(IpcTransportTest, EmbeddedNulInPipeNameRejected) {
  auto tokens = std::make_shared<deterministic_token_source>(
      deterministic_token_source::default_token());
  for (const bool is_server : {true, false}) {
    auto channel = make_channel(role::worker, tokens, capture_responses(),
                                nullptr);
    ASSERT_NE(channel, nullptr);
    pipe_transport_options options;
    options.pipe_name = unique_pipe_name();
    options.pipe_name.push_back('\0');
    options.pipe_name += "suffix";
    options.is_server = is_server;
    options.expected_peer_pid = self_pid();
    const auto created =
        named_pipe_transport::create(options, channel.get());
    ASSERT_FALSE(created.has_value());
    EXPECT_EQ(created.error().code, qcore::errors::kInvalidArgument);
  }
}

TEST_F(IpcTransportTest, EarlyClientCloseLeavesInstanceReusable) {
  const std::string pipe = unique_pipe_name();
  const std::uint32_t self = self_pid();
  auto tokens = std::make_shared<deterministic_token_source>(
      deterministic_token_source::default_token());
  auto server_channel = make_channel(role::worker, tokens,
                                     capture_responses(), nullptr);
  ASSERT_NE(server_channel, nullptr);
  auto server_transport = make_transport(
      pipe, true, server_channel.get(), self, std::nullopt,
      std::chrono::milliseconds(3000));
  ASSERT_NE(server_transport, nullptr);

  bool first_connected = false;
  std::thread server_thread([&] {
    first_connected = server_transport->connect().has_value();
  });
  // Raw client: connect as soon as the instance exists, close at
  // once — the server's accept races this close.
  const std::wstring wide_pipe(pipe.begin(), pipe.end());
  // WaitNamedPipeW does not wait for a pipe to be created — it
  // fails immediately with ERROR_FILE_NOT_FOUND until the server
  // thread creates the instance. Poll for the instance, then
  // connect (run #189: the single call raced instance creation).
  HANDLE raw = INVALID_HANDLE_VALUE;
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::milliseconds(3000);
  while (std::chrono::steady_clock::now() < deadline) {
    if (::WaitNamedPipeW(wide_pipe.c_str(), 100) != 0) {
      raw = ::CreateFileW(wide_pipe.c_str(), GENERIC_READ | GENERIC_WRITE,
                          0, nullptr, OPEN_EXISTING, 0, nullptr);
      if (raw != INVALID_HANDLE_VALUE) {
        break;
      }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  ASSERT_NE(raw, INVALID_HANDLE_VALUE);
  ::CloseHandle(raw);
  server_thread.join();
  if (first_connected) {
    // The accept won the race; drop the dead peer explicitly.
    server_transport->disconnect();
  }

  auto client_channel = make_channel(role::host, tokens,
                                     ignore_responses(), &worker_router_);
  ASSERT_NE(client_channel, nullptr);
  auto client_transport = make_transport(
      pipe, false, client_channel.get(), std::nullopt, self,
      std::chrono::milliseconds(3000));
  ASSERT_NE(client_transport, nullptr);
  connect_pair(server_transport.get(), server_channel.get(),
               client_transport.get(), client_channel.get());
  ASSERT_TRUE(pump_until(
      [&] {
        return server_channel->state() == channel_state::connected &&
               client_channel->state() == channel_state::connected;
      },
      std::chrono::milliseconds(5000), server_transport.get(),
      client_transport.get()));
  EXPECT_TRUE(server_transport->is_connected());
  EXPECT_TRUE(client_transport->is_connected());
}

// D-14: destroying a connected transport fires NO channel
// callbacks; the pending call is completed exactly once by the
// channel's own close path afterwards. close()/disconnect() are
// idempotent: repeats neither re-fire callbacks nor re-enter the
// channel's reconnecting state.
TEST_F(IpcTransportTest, TeardownFiresNoCallbacksAndCloseIsIdempotent) {
  const std::string pipe = unique_pipe_name();
  const std::uint32_t self = self_pid();
  auto tokens = std::make_shared<deterministic_token_source>(
      deterministic_token_source::default_token());
  auto server_channel = make_channel(role::worker, tokens,
                                     capture_responses(), nullptr);
  ASSERT_NE(server_channel, nullptr);
  auto client_channel = make_channel(role::host, tokens,
                                     ignore_responses(), &worker_router_);
  ASSERT_NE(client_channel, nullptr);
  auto server_transport = make_transport(pipe, true, server_channel.get(),
                                         self);
  ASSERT_NE(server_transport, nullptr);
  auto client_transport = make_transport(pipe, false, client_channel.get(),
                                         std::nullopt, self);
  ASSERT_NE(client_transport, nullptr);
  connect_pair(server_transport.get(), server_channel.get(),
               client_transport.get(), client_channel.get());
  ASSERT_TRUE(pump_until(
      [&] {
        return server_channel->state() == channel_state::connected &&
               client_channel->state() == channel_state::connected;
      },
      std::chrono::milliseconds(5000), server_transport.get(),
      client_transport.get()));

  const auto sent =
      server_channel->send_request("demo.echo", std::vector<std::uint8_t>{'x'});
  ASSERT_TRUE(sent.has_value()) << sent.error().to_string();
  EXPECT_EQ(server_channel->pending_count(), 1U);

  // Destroy the transport with the call still pending: no
  // callback inside the destructor.
  server_transport.reset();
  EXPECT_TRUE(responses_.empty());
  EXPECT_EQ(server_channel->pending_count(), 1U);

  // The channel's own close path completes it exactly once.
  server_channel->close();
  ASSERT_EQ(responses_.size(), 1U);
  EXPECT_EQ(server_channel->pending_count(), 0U);
  server_channel->close();
  EXPECT_EQ(responses_.size(), 1U);

  // disconnect() twice on the surviving side: the second call is
  // a no-op (no re-entry, no second notification).
  client_transport->disconnect();
  const channel_state after_first = client_channel->state();
  client_transport->disconnect();
  EXPECT_EQ(client_channel->state(), after_first);
  client_transport->close();
  client_transport->close();
  EXPECT_EQ(client_channel->state(), channel_state::closed);
}

#endif  // _WIN32
