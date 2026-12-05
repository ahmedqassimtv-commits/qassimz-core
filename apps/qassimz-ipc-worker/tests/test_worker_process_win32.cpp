// APP-02/APP-03 (defect sweep Commit 10): real-worker process
// tests — token scrubbing from the environment and the bounded
// shutdown drain with an injected write delay. Windows only (the
// worker speaks Named Pipes); the portable gating tests live in
// test_worker_demo_handlers.cpp / test_worker_prod_handlers.cpp.
#include <gtest/gtest.h>

#ifdef _WIN32

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <windows.h>

#include "detail/win32_util.hpp"
#include "qcore/ipc/auth.hpp"
#include "qcore/ipc/channel.hpp"
#include "qcore/ipc/process.hpp"
#include "qcore/ipc/protocol.hpp"
#include "qcore/ipc/router.hpp"
#include "qcore/ipc/transport.hpp"

namespace {

using namespace std::chrono_literals;
using qcore::ipc::channel;
using qcore::ipc::channel_state;
using qcore::ipc::child_process;
using qcore::ipc::child_process_options;
using qcore::ipc::default_authorizer;
using qcore::ipc::deterministic_token_source;
using qcore::ipc::envelope;
using qcore::ipc::named_pipe_transport;
using qcore::ipc::pipe_transport_options;
using qcore::ipc::role;
using qcore::ipc::router;
using qcore::ipc::session_token;
using qcore::ipc::system_clock_source;

std::string worker_exe_path() {
  wchar_t buffer[MAX_PATH];
  const DWORD length = ::GetModuleFileNameW(nullptr, buffer, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    return {};
  }
  std::wstring path(buffer, length);
  const std::size_t slash = path.find_last_of(L"\\/");
  const std::wstring dir =
      slash == std::wstring::npos ? std::wstring{} : path.substr(0, slash + 1U);
  const auto exe =
      qcore::ipc::detail::wide_to_utf8(dir + L"qassimz-ipc-worker-test.exe");
  return exe.has_value() ? exe.value() : std::string{};
}

std::string unique_pipe_name() {
  static int counter = 0;
  return "\\\\.\\pipe\\qassimz-worker-test-" +
         std::to_string(::GetCurrentProcessId()) + "-" +
         std::to_string(++counter);
}

struct host_side {
  std::shared_ptr<deterministic_token_source> tokens =
      std::make_shared<deterministic_token_source>();
  std::shared_ptr<default_authorizer> authorizer =
      std::make_shared<default_authorizer>();
  router router_;
  std::vector<std::pair<std::uint64_t, qcore::result<envelope>>> responses;
  std::unique_ptr<channel> chan;
  std::unique_ptr<named_pipe_transport> transport;

  bool pump_until_connected() {
    const auto deadline = std::chrono::steady_clock::now() + 5000ms;
    while (std::chrono::steady_clock::now() < deadline) {
      static_cast<void>(transport->pump());
      if (chan->state() == channel_state::connected) {
        return true;
      }
      ::Sleep(1);
    }
    return false;
  }

  // Sends one request and waits for its response payload.
  std::optional<std::vector<std::uint8_t>> call(const char* type,
                                                std::chrono::milliseconds wait) {
    const auto sent = chan->send_request(type, {});
    if (!sent.has_value()) {
      return std::nullopt;
    }
    const auto deadline = std::chrono::steady_clock::now() + wait;
    while (std::chrono::steady_clock::now() < deadline) {
      static_cast<void>(transport->pump());
      for (const auto& [id, outcome] : responses) {
        if (id == sent.value()) {
          return outcome.has_value()
                     ? std::optional<std::vector<std::uint8_t>>(
                           outcome.value().payload)
                     : std::nullopt;
        }
      }
      ::Sleep(1);
    }
    return std::nullopt;
  }
};

std::unique_ptr<host_side> make_host(const std::string& pipe,
                                     std::uint32_t worker_pid) {
  auto host = std::make_unique<host_side>();
  host_side* raw = host.get();
  qcore::ipc::channel_options options;
  options.peer_role = role::worker;
  auto created = channel::create(
      options, std::make_shared<system_clock_source>(), host->tokens,
      host->authorizer, &host->router_,
      [raw](std::uint64_t id, qcore::result<envelope> outcome) {
        raw->responses.emplace_back(id, std::move(outcome));
      });
  if (!created.has_value()) {
    return nullptr;
  }
  host->chan = std::move(created).take_value();
  pipe_transport_options transport_options;
  transport_options.pipe_name = pipe;
  transport_options.is_server = true;
  transport_options.connect_timeout = 5000ms;
  transport_options.pump_timeout = 5ms;
  transport_options.expected_peer_pid = worker_pid;
  auto transport = named_pipe_transport::create(transport_options,
                                                host->chan.get());
  if (!transport.has_value()) {
    return nullptr;
  }
  host->transport = std::move(transport).take_value();
  return host;
}

std::unique_ptr<child_process> launch_worker(
    const std::string& pipe, const session_token& token,
    const std::vector<std::pair<std::string, std::string>>& extra_env) {
  child_process_options options;
  options.exe_path = worker_exe_path();
  options.arguments_list = {pipe};
  options.env_extra = {
      {"QASSIMZ_IPC_TOKEN",
       qcore::ipc::detail::hex_encode(token.data(), token.size())},
      {"QASSIMZ_IPC_HOST_PID", std::to_string(::GetCurrentProcessId())}};
  for (const auto& entry : extra_env) {
    options.env_extra.push_back(entry);
  }
  auto launched = child_process::launch(options, nullptr);
  if (!launched.has_value()) {
    return nullptr;
  }
  return std::move(launched).take_value();
}

}  // namespace

// APP-02: after startup the worker's environment no longer carries
// QASSIMZ_IPC_TOKEN (the testing-only demo.envcheck handler reports
// the live environment).
TEST(WorkerProcess, WorkerScrubsTokenFromEnv) {
  const std::string pipe = unique_pipe_name();
  const session_token token = deterministic_token_source::default_token();
  auto worker = launch_worker(pipe, token, {});
  ASSERT_NE(worker, nullptr);
  auto host = make_host(pipe, worker->pid());
  ASSERT_NE(host, nullptr);
  ASSERT_TRUE(host->transport->connect().has_value());
  ASSERT_TRUE(host->chan->begin_handshake().has_value());
  ASSERT_TRUE(host->pump_until_connected());

  const auto answer = host->call("demo.envcheck", 5000ms);
  ASSERT_TRUE(answer.has_value());
  const auto answer_bytes = answer.value_or(std::vector<std::uint8_t>{});
  EXPECT_EQ(std::string(answer_bytes.begin(), answer_bytes.end()), "absent");

  const auto bye = host->call("demo.shutdown", 5000ms);
  ASSERT_TRUE(bye.has_value());
  const auto exit = worker->wait_for_exit(5000ms);
  ASSERT_TRUE(exit.has_value()) << exit.error().to_string();
  EXPECT_EQ(exit.value(), 0U);
}

// APP-03: with an injected per-pump write delay the "bye" response
// still arrives and the worker exits 0 (bounded drain); with a
// delay beyond the drain deadline the worker exits 2 promptly
// instead of hanging.
TEST(WorkerProcess, WorkerShutdownDrainDeliversBye) {
  const session_token token = deterministic_token_source::default_token();
  {
    const std::string pipe = unique_pipe_name();
    auto worker =
        launch_worker(pipe, token, {{"QASSIMZ_WORKER_DRAIN_DELAY_MS", "150"}});
    ASSERT_NE(worker, nullptr);
    auto host = make_host(pipe, worker->pid());
    ASSERT_NE(host, nullptr);
    ASSERT_TRUE(host->transport->connect().has_value());
    ASSERT_TRUE(host->chan->begin_handshake().has_value());
    ASSERT_TRUE(host->pump_until_connected());
    const auto bye = host->call("demo.shutdown", 5000ms);
    ASSERT_TRUE(bye.has_value());
    const auto bye_bytes = bye.value_or(std::vector<std::uint8_t>{});
    EXPECT_EQ(std::string(bye_bytes.begin(), bye_bytes.end()), "bye");
    const auto exit = worker->wait_for_exit(5000ms);
    ASSERT_TRUE(exit.has_value()) << exit.error().to_string();
    EXPECT_EQ(exit.value(), 0U);
  }
  {
    const std::string pipe = unique_pipe_name();
    auto worker = launch_worker(
        pipe, token, {{"QASSIMZ_WORKER_DRAIN_DELAY_MS", "3000"}});
    ASSERT_NE(worker, nullptr);
    auto host = make_host(pipe, worker->pid());
    ASSERT_NE(host, nullptr);
    ASSERT_TRUE(host->transport->connect().has_value());
    ASSERT_TRUE(host->chan->begin_handshake().has_value());
    ASSERT_TRUE(host->pump_until_connected());
    const auto sent = host->chan->send_request("demo.shutdown", {});
    ASSERT_TRUE(sent.has_value());
    // Flush the request onto the pipe: send_request only queues it
    // in the channel; without host pumps the worker never sees the
    // shutdown (run #132: wait_for_exit timed out with the worker
    // still waiting for a request that never left this process).
    const auto flush_deadline =
        std::chrono::steady_clock::now() + 5000ms;
    while (host->chan->has_outbound() &&
           std::chrono::steady_clock::now() < flush_deadline) {
      static_cast<void>(host->transport->pump());
      ::Sleep(1);
    }
    ASSERT_FALSE(host->chan->has_outbound())
        << "shutdown request never flushed to the worker";
    // The worker must give up at its 2 s drain deadline (exit 2)
    // rather than hang in the drain loop.
    const auto started = std::chrono::steady_clock::now();
    const auto exit = worker->wait_for_exit(8000ms);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started);
    ASSERT_TRUE(exit.has_value()) << exit.error().to_string();
    EXPECT_EQ(exit.value(), 2U);
    EXPECT_LT(elapsed, 8000ms);
  }
}

#endif  // _WIN32
