// Worker supervisor tests (Phase 06 Step 2): the host must own
// the worker process for real — a killed worker fails its
// in-flight request and restarts, a worker that never handshakes
// or speaks the wrong version is rejected with a named error
// (never a hang), a crash loop stops at the cap, shutdown with a
// request in flight is bounded, and a second host instance is
// refused by the storage lock before any worker launches. Every
// test names the failure it catches.
//
// The job-object limit flags (KILL_ON_JOB_CLOSE |
// DIE_ON_UNHANDLED_EXCEPTION, no breakaway) are already pinned by
// IpcTransportTest.JobLimitFlagsHardened; not duplicated here.
//
// The policy tests are pure and platform-independent; the
// supervisor tests need real processes and Named Pipes (Windows
// CI). All waits are bounded: a regression must fail by name,
// not hang the job.
#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>

#include "supervision_policy.hpp"

namespace {

using namespace std::chrono_literals;
namespace detail = qcore::host::detail;

// Catches a backoff that does not double, exceeds its cap, or
// overflows on a long failure streak.
TEST(SupervisionPolicy, BackoffSequenceAndCap) {
  const detail::supervision_policy policy;
  EXPECT_EQ(detail::restart_delay(policy, 0), 0ms);
  EXPECT_EQ(detail::restart_delay(policy, 1), 250ms);
  EXPECT_EQ(detail::restart_delay(policy, 2), 500ms);
  EXPECT_EQ(detail::restart_delay(policy, 3), 1000ms);
  EXPECT_EQ(detail::restart_delay(policy, 4), 2000ms);
  EXPECT_EQ(detail::restart_delay(policy, 5), 4000ms);
  EXPECT_EQ(detail::restart_delay(policy, 6), 5000ms);
  EXPECT_EQ(detail::restart_delay(policy, 100), 5000ms);
}

// Catches an off-by-one that would restart forever (or give up
// one restart early): the budget is spent only when consecutive
// failures EXCEED max_restarts.
TEST(SupervisionPolicy, BudgetExhaustedAtCap) {
  detail::supervision_policy policy;
  policy.max_restarts = 5;
  EXPECT_FALSE(detail::restart_budget_exhausted(policy, 5));
  EXPECT_TRUE(detail::restart_budget_exhausted(policy, 6));
  policy.max_restarts = 0;
  EXPECT_TRUE(detail::restart_budget_exhausted(policy, 1));
}

// Catches a stability rule that resets the budget for a flapping
// worker (connect, die, repeat) or never resets it for a worker
// that ran healthily for a long time.
TEST(SupervisionPolicy, StabilityResetsFailureCount) {
  const detail::supervision_policy policy;
  EXPECT_TRUE(detail::connection_was_stable(policy, 10000ms));
  EXPECT_FALSE(detail::connection_was_stable(policy, 9999ms));
  EXPECT_EQ(detail::next_failure_count(policy, 4, 10000ms), 1U);
  EXPECT_EQ(detail::next_failure_count(policy, 4, 9999ms), 5U);
  EXPECT_EQ(detail::next_failure_count(policy, 0, 0ms), 1U);
}

}  // namespace

#ifdef _WIN32

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <windows.h>

#include "qcore/error.hpp"
#include "qcore/host/host.hpp"
#include "qcore/host/worker_supervisor.hpp"
#include "qcore/ipc/process.hpp"
#include "qcore/ipc/protocol.hpp"
#include "qcore/result.hpp"
#include "qcore/storage/errors.hpp"
#include "qcore/storage/instance_lock.hpp"

namespace {

using qcore::host::worker_state;
using qcore::host::worker_supervisor;
using qcore::host::worker_supervisor_options;
namespace ipc_errors = qcore::ipc::errors;

std::filesystem::path worker_exe_path() {
  std::vector<wchar_t> buffer(4096, L'\0');
  const DWORD length =
      ::GetModuleFileNameW(nullptr, buffer.data(),
                           static_cast<DWORD>(buffer.size()));
  if (length == 0 || length >= buffer.size()) {
    return {};
  }
  return std::filesystem::path(
             std::wstring(buffer.data(),
                          static_cast<std::size_t>(length)))
             .parent_path() /
         "qassimz-ipc-worker.exe";
}

std::unique_ptr<worker_supervisor> make_supervisor(
    const std::vector<std::pair<std::string, std::string>>& extra_env) {
  worker_supervisor_options options;
  options.worker_exe = worker_exe_path();
  options.extra_env = extra_env;
  auto made = worker_supervisor::create(std::move(options));
  if (!made.has_value()) {
    return nullptr;
  }
  return std::move(made).take_value();
}

bool wait_for_state(worker_supervisor& supervisor, worker_state wanted,
                    std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (std::chrono::steady_clock::now() < deadline) {
    if (supervisor.status().state == wanted) {
      return true;
    }
    std::this_thread::sleep_for(10ms);
  }
  return supervisor.status().state == wanted;
}

// Records one call() outcome; the callback runs on the pump
// thread, the test thread waits here.
struct call_probe {
  std::mutex mutex;
  std::condition_variable wake;
  std::optional<qcore::result<std::vector<std::uint8_t>>> outcome;
  int calls = 0;

  worker_supervisor::call_callback callback() {
    return [this](qcore::result<std::vector<std::uint8_t>> result) {
      {
        std::lock_guard<std::mutex> lock(mutex);
        ++calls;
        outcome = std::move(result);
      }
      wake.notify_all();
    };
  }

  bool wait(std::chrono::milliseconds timeout) {
    std::unique_lock<std::mutex> lock(mutex);
    return wake.wait_for(lock, timeout,
                         [this] { return outcome.has_value(); });
  }
};

bool kill_pid(std::uint32_t pid) {
  HANDLE process = ::OpenProcess(PROCESS_TERMINATE, FALSE, pid);
  if (process == nullptr) {
    return false;
  }
  const BOOL terminated = ::TerminateProcess(process, 1);
  ::CloseHandle(process);
  return terminated != FALSE;
}

HANDLE open_process_handle(std::uint32_t pid) {
  return ::OpenProcess(SYNCHRONIZE, FALSE, pid);
}

int last_error_code(worker_supervisor& supervisor) {
  return supervisor.status()
      .last_error.value_or(qcore::error{})
      .code;
}

}  // namespace

// Catches a supervisor that hangs, drops, or double-fires a
// request when the worker dies mid-flight, and one that fails to
// restart the worker afterwards.
TEST(WorkerSupervisor, WorkerKilledMidRequestFailsRequestAndRestarts) {
  auto supervisor = make_supervisor({});
  ASSERT_NE(supervisor, nullptr);
  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(10000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  ASSERT_EQ(outcome.value().state, worker_state::running);
  const std::uint32_t first_pid = outcome.value().worker_pid;
  ASSERT_NE(first_pid, 0U);

  call_probe probe;
  supervisor->call("demo.delay", {1U, 2U, 3U}, probe.callback());
  // demo.delay answers after 300 ms; kill inside that window so
  // the request is genuinely in flight.
  std::this_thread::sleep_for(100ms);
  ASSERT_TRUE(kill_pid(first_pid));

  ASSERT_TRUE(probe.wait(5000ms)) << "in-flight call never completed";
  EXPECT_EQ(probe.calls, 1);
  ASSERT_TRUE(probe.outcome.has_value());
  ASSERT_FALSE(probe.outcome.value().has_value());
  EXPECT_EQ(probe.outcome.value().error().code,
            ipc_errors::kIpcNotConnected);

  // Wait for the NEW launch, not just any `running` snapshot: the
  // pre-restart snapshot can still read `running` in the instant
  // the failed call's callback fires (run #163 race). All three
  // must hold together: a restart was counted, the state is
  // running again, and the pid is a different process.
  bool restarted = false;
  const auto restart_deadline =
      std::chrono::steady_clock::now() + 10000ms;
  while (std::chrono::steady_clock::now() < restart_deadline) {
    const auto current = supervisor->status();
    if (current.restart_count >= 1U &&
        current.state == worker_state::running &&
        current.worker_pid != first_pid && current.worker_pid != 0U) {
      restarted = true;
      break;
    }
    std::this_thread::sleep_for(10ms);
  }
  ASSERT_TRUE(restarted) << "worker did not restart after being killed";
  EXPECT_GE(supervisor->status().restart_count, 1U);

  call_probe ping;
  supervisor->call("worker.ping", {'x'}, ping.callback());
  ASSERT_TRUE(ping.wait(5000ms));
  ASSERT_TRUE(ping.outcome.has_value());
  ASSERT_TRUE(ping.outcome.value().has_value())
      << ping.outcome.value().error().to_string();
  EXPECT_EQ(ping.outcome.value().value(),
            std::vector<std::uint8_t>{'x'});

  EXPECT_TRUE(supervisor->stop().has_value());
}

// Catches a supervisor that waits forever for a handshake that
// never completes instead of surfacing kIpcTimeout.
TEST(WorkerSupervisor, WorkerNeverHandshakesTimesOut) {
  worker_supervisor_options options;
  options.worker_exe = worker_exe_path();
  options.handshake_timeout = 2000ms;
  options.max_restarts = 0;
  options.extra_env = {{"QASSIMZ_WORKER_TEST_MODE", "never-handshake"}};
  auto made = worker_supervisor::create(std::move(options));
  ASSERT_TRUE(made.has_value());
  auto supervisor = std::move(made).take_value();

  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(15000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  EXPECT_EQ(outcome.value().state, worker_state::failed);
  EXPECT_EQ(last_error_code(*supervisor), ipc_errors::kIpcTimeout);
  EXPECT_TRUE(supervisor->stop().has_value());
}

// Catches a version check that accepts (or hangs on) a peer
// speaking protocol version 2 instead of rejecting it with
// kIpcUnsupportedVersion.
TEST(WorkerSupervisor, WrongVersionRejected) {
  worker_supervisor_options options;
  options.worker_exe = worker_exe_path();
  options.max_restarts = 0;
  options.extra_env = {{"QASSIMZ_WORKER_TEST_MODE", "wrong-version"}};
  auto made = worker_supervisor::create(std::move(options));
  ASSERT_TRUE(made.has_value());
  auto supervisor = std::move(made).take_value();

  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(15000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  EXPECT_EQ(outcome.value().state, worker_state::failed);
  EXPECT_EQ(last_error_code(*supervisor),
            ipc_errors::kIpcUnsupportedVersion);
  EXPECT_TRUE(supervisor->stop().has_value());
}

// Catches a handshake that connects a worker presenting the
// wrong session token instead of rejecting it with
// kIpcInvalidToken.
TEST(WorkerSupervisor, BadTokenRejected) {
  worker_supervisor_options options;
  options.worker_exe = worker_exe_path();
  options.max_restarts = 0;
  options.extra_env = {{"QASSIMZ_WORKER_TEST_MODE", "bad-token"}};
  auto made = worker_supervisor::create(std::move(options));
  ASSERT_TRUE(made.has_value());
  auto supervisor = std::move(made).take_value();

  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(15000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  EXPECT_EQ(outcome.value().state, worker_state::failed);
  EXPECT_EQ(last_error_code(*supervisor), ipc_errors::kIpcInvalidToken);
  EXPECT_TRUE(supervisor->stop().has_value());
}

// Catches a crash loop that spins forever (or stops early):
// exactly max_restarts restarts happen, then the terminal failed
// state holds with no further launches. Also proves start()
// after the terminal state begins a fresh cycle.
TEST(WorkerSupervisor, CrashLoopStopsAtCap) {
  worker_supervisor_options options;
  options.worker_exe = worker_exe_path();
  options.max_restarts = 3;
  options.restart_base_delay = 50ms;
  options.restart_max_delay = 100ms;
  options.extra_env = {{"QASSIMZ_WORKER_TEST_MODE", "exit-immediately"}};
  auto made = worker_supervisor::create(std::move(options));
  ASSERT_TRUE(made.has_value());
  auto supervisor = std::move(made).take_value();

  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(20000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  EXPECT_EQ(outcome.value().state, worker_state::failed);
  EXPECT_EQ(outcome.value().restart_count, 3U);
  EXPECT_EQ(outcome.value().worker_pid, 0U);

  std::this_thread::sleep_for(1000ms);
  EXPECT_EQ(supervisor->status().state, worker_state::failed);
  EXPECT_EQ(supervisor->status().restart_count, 3U);

  ASSERT_TRUE(supervisor->start().has_value())
      << "start() after the terminal failed state must be accepted";
  const auto second = supervisor->wait_first_outcome(20000ms);
  ASSERT_TRUE(second.has_value()) << second.error().to_string();
  EXPECT_EQ(second.value().state, worker_state::failed);
  EXPECT_EQ(second.value().restart_count, 3U);
  EXPECT_TRUE(supervisor->stop().has_value());
}

// Catches a stop() that hangs behind an in-flight request, drops
// its callback, or leaves the worker process alive.
TEST(WorkerSupervisor, ShutdownWithRequestInFlight) {
  auto supervisor = make_supervisor({});
  ASSERT_NE(supervisor, nullptr);
  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(10000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  ASSERT_EQ(outcome.value().state, worker_state::running);
  HANDLE worker_process =
      open_process_handle(outcome.value().worker_pid);
  ASSERT_NE(worker_process, nullptr);

  call_probe probe;
  supervisor->call("demo.delay", {9U}, probe.callback());
  const auto started = std::chrono::steady_clock::now();
  EXPECT_TRUE(supervisor->stop().has_value());
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - started);
  EXPECT_LT(elapsed, 5000ms);

  ASSERT_TRUE(probe.wait(5000ms));
  EXPECT_EQ(probe.calls, 1);
  ASSERT_TRUE(probe.outcome.has_value());
  ASSERT_FALSE(probe.outcome.value().has_value());
  EXPECT_EQ(probe.outcome.value().error().code,
            ipc_errors::kIpcNotConnected);
  EXPECT_EQ(::WaitForSingleObject(worker_process, 0),
            static_cast<DWORD>(WAIT_OBJECT_0));
  ::CloseHandle(worker_process);
  EXPECT_EQ(supervisor->status().state, worker_state::stopped);
}

// Catches API misuse that would hang or crash instead of failing
// fast: stop/wait/call before start, double start.
TEST(WorkerSupervisor, SupervisorGuards) {
  auto supervisor = make_supervisor({});
  ASSERT_NE(supervisor, nullptr);
  EXPECT_TRUE(supervisor->stop().has_value());
  EXPECT_EQ(supervisor->status().state, worker_state::stopped);
  EXPECT_FALSE(supervisor->wait_first_outcome(100ms).has_value());

  call_probe probe;
  supervisor->call("worker.ping", {}, probe.callback());
  ASSERT_TRUE(probe.wait(1000ms));
  ASSERT_TRUE(probe.outcome.has_value());
  EXPECT_FALSE(probe.outcome.value().has_value());
  EXPECT_EQ(probe.outcome.value().error().code,
            ipc_errors::kIpcNotConnected);

  ASSERT_TRUE(supervisor->start().has_value());
  EXPECT_FALSE(supervisor->start().has_value())
      << "second start() while running must be rejected";
  EXPECT_TRUE(supervisor->stop().has_value());
  EXPECT_TRUE(supervisor->stop().has_value())
      << "stop() must be idempotent";
}

// Catches a second host instance launching (or touching) a
// worker before the storage instance lock refuses it, and a
// teardown that orphans the worker process.
TEST(WorkerSupervisor, SecondInstanceRefusedBeforeWorker) {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() /
      ("qassimz-ws-second-instance-" +
       std::to_string(
           static_cast<unsigned long>(::GetCurrentProcessId())));
  std::error_code ignored;
  std::filesystem::remove_all(root, ignored);
  std::filesystem::create_directories(root);

  qcore::host::host_options options;
  options.app_id = "QASSIMZ.Test";
  options.storage_root = root;
  options.enable_worker = true;
  options.worker_exe_path = worker_exe_path();

  {
    auto lock_made =
        qcore::storage::instance_lock::acquire(root / "instance.lock");
    ASSERT_TRUE(lock_made.has_value()) << lock_made.error().to_string();
    auto created = qcore::host::host::create(options);
    ASSERT_FALSE(created.has_value())
        << "second instance must be refused by the storage lock";
    EXPECT_EQ(created.error().code,
              qcore::storage::errors::kStorageAlreadyRunning);
  }  // lock released here

  std::atomic<qcore::host::host*> published{nullptr};
  std::atomic<int> exit_code{-1};
  std::thread runner([&] {
    auto created = qcore::host::host::create(options);
    if (!created.has_value()) {
      exit_code.store(-2);
      return;
    }
    auto app_host = std::move(created).take_value();
    published.store(app_host.get(), std::memory_order_release);
    exit_code.store(app_host->run());
  });

  qcore::host::host* app_host = nullptr;
  const auto publish_deadline =
      std::chrono::steady_clock::now() + 10000ms;
  while (std::chrono::steady_clock::now() < publish_deadline) {
    app_host = published.load(std::memory_order_acquire);
    if (app_host != nullptr) {
      break;
    }
    std::this_thread::sleep_for(10ms);
  }
  // Explicit null guard (not ASSERT_NE): the analyzer does not
  // model ASSERT_NE as a dominating check (C6011, run #163), and
  // an early test return must never leave `runner` joinable
  // (that would std::terminate instead of failing by name).
  if (app_host == nullptr) {
    runner.join();
    FAIL() << "host::create did not succeed";
    return;
  }
  // Wait until the host is fully running before shutting down:
  // request_shutdown during WebView2 startup exercises a known
  // Phase 03 teardown race (pending controller-created callback
  // vs adapter free in DestroyWindow) that is out of scope here
  // and tracked separately — this test measures instance refusal
  // and ordered teardown, not startup-abort teardown.
  bool reached_running = false;
  const auto running_deadline =
      std::chrono::steady_clock::now() + 10000ms;
  while (std::chrono::steady_clock::now() < running_deadline) {
    if (app_host->current_state() ==
        qcore::host::lifecycle_state::running) {
      reached_running = true;
      break;
    }
    std::this_thread::sleep_for(10ms);
  }
  EXPECT_TRUE(reached_running)
      << "host did not reach running within 10 s";
  const qcore::host::host_worker_status worker =
      app_host->worker_status();
  EXPECT_TRUE(worker.enabled);
  EXPECT_EQ(worker.state, "running") << worker.last_error;
  HANDLE worker_process = open_process_handle(worker.worker_pid);
  ASSERT_NE(worker_process, nullptr);

  const auto shutdown = app_host->request_shutdown();
  EXPECT_TRUE(shutdown.has_value());
  runner.join();
  EXPECT_EQ(exit_code.load(), qcore::host::kExitClean);
  EXPECT_EQ(::WaitForSingleObject(worker_process, 5000),
            static_cast<DWORD>(WAIT_OBJECT_0))
      << "worker process survived host teardown";
  ::CloseHandle(worker_process);
  std::filesystem::remove_all(root, ignored);
}

// Catches a job_object option that is accepted but not actually
// enforced in the kernel limit flags (or that leaks into the
// default flag set existing callers rely on).
TEST(WorkerSupervisor, JobObjectActiveProcessLimitOption) {
  auto default_job = qcore::ipc::job_object::create();
  ASSERT_TRUE(default_job.has_value())
      << default_job.error().to_string();
  const auto default_flags = default_job.value()->limit_flags();
  ASSERT_TRUE(default_flags.has_value());
  EXPECT_EQ(default_flags.value() & JOB_OBJECT_LIMIT_ACTIVE_PROCESS,
            0U)
      << "default job must keep the pre-option flag set";

  qcore::ipc::job_object_options limited_options;
  limited_options.active_process_limit = 1;
  auto limited_job = qcore::ipc::job_object::create(limited_options);
  ASSERT_TRUE(limited_job.has_value())
      << limited_job.error().to_string();
  const auto limited_flags = limited_job.value()->limit_flags();
  ASSERT_TRUE(limited_flags.has_value());
  EXPECT_NE(limited_flags.value() & JOB_OBJECT_LIMIT_ACTIVE_PROCESS,
            0U)
      << "active-process limit option did not reach the job";
  EXPECT_NE(limited_flags.value() & JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE,
            0U);
}

// Catches a supervised worker that can spawn its own children
// (order 2.1: the worker fills its job alone, so CreateProcess
// from inside it must fail).
TEST(WorkerSupervisor, WorkerCannotSpawnChildren) {
  auto supervisor = make_supervisor({});
  ASSERT_NE(supervisor, nullptr);
  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(10000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  ASSERT_EQ(outcome.value().state, worker_state::running);

  call_probe probe;
  supervisor->call("demo.spawn", {}, probe.callback());
  ASSERT_TRUE(probe.wait(5000ms)) << "demo.spawn never completed";
  ASSERT_TRUE(probe.outcome.has_value());
  ASSERT_TRUE(probe.outcome.value().has_value())
      << probe.outcome.value().error().to_string();
  const std::vector<std::uint8_t>& payload =
      probe.outcome.value().value();
  const std::string answer(payload.begin(), payload.end());
  EXPECT_EQ(answer.rfind("blocked:", 0), 0U)
      << "worker spawned a child inside its job: " << answer;

  EXPECT_TRUE(supervisor->stop().has_value());
}

// Catches a worker failure after startup that stays invisible
// (log + bridge event only) or a notification that refires on
// every poll while the state stays failed. The worker exe does
// not exist, so every launch fails fast and the supervisor
// exhausts its restart budget after startup.
TEST(WorkerSupervisor, WorkerFailureAfterStartupNotifiesOnce) {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() /
      ("qassimz-ws-notify-once-" +
       std::to_string(
           static_cast<unsigned long>(::GetCurrentProcessId())));
  std::error_code ignored;
  std::filesystem::remove_all(root, ignored);
  std::filesystem::create_directories(root);

  std::atomic<int> notifications{0};
  std::atomic<qcore::host::host*> published{nullptr};
  std::atomic<int> exit_code{-1};

  qcore::host::host_options options;
  options.app_id = "QASSIMZ.Test";
  options.storage_root = root;
  options.enable_worker = true;
  options.worker_exe_path = root / "no-such-worker.exe";
  options.on_worker_failed =
      [&notifications](const qcore::host::host_worker_status& status) {
        EXPECT_EQ(status.state, "failed");
        EXPECT_FALSE(status.last_error.empty());
        notifications.fetch_add(1);
      };

  std::thread runner([&] {
    auto created = qcore::host::host::create(options);
    if (!created.has_value()) {
      exit_code.store(-2);
      return;
    }
    auto app_host = std::move(created).take_value();
    published.store(app_host.get(), std::memory_order_release);
    exit_code.store(app_host->run());
  });

  qcore::host::host* app_host = nullptr;
  const auto publish_deadline =
      std::chrono::steady_clock::now() + 20000ms;
  while (std::chrono::steady_clock::now() < publish_deadline) {
    app_host = published.load(std::memory_order_acquire);
    if (app_host != nullptr) {
      break;
    }
    std::this_thread::sleep_for(10ms);
  }
  if (app_host == nullptr) {
    runner.join();
    FAIL() << "host::create did not succeed";
    return;
  }

  bool reached_running = false;
  const auto running_deadline =
      std::chrono::steady_clock::now() + 10000ms;
  while (std::chrono::steady_clock::now() < running_deadline) {
    if (app_host->current_state() ==
        qcore::host::lifecycle_state::running) {
      reached_running = true;
      break;
    }
    std::this_thread::sleep_for(10ms);
  }
  EXPECT_TRUE(reached_running)
      << "host did not reach running within 10 s";

  bool notified = false;
  const auto notify_deadline =
      std::chrono::steady_clock::now() + 30000ms;
  while (std::chrono::steady_clock::now() < notify_deadline) {
    if (notifications.load() >= 1) {
      notified = true;
      break;
    }
    std::this_thread::sleep_for(50ms);
  }
  EXPECT_TRUE(notified)
      << "on_worker_failed never fired for a post-startup failure";
  // At least one more memory-timer poll cycle (5 s) with the
  // state still failed: the latch must not refire.
  std::this_thread::sleep_for(6000ms);
  EXPECT_EQ(notifications.load(), 1)
      << "on_worker_failed refired while the state stayed failed";
  EXPECT_EQ(app_host->worker_status().state, "failed");

  const auto shutdown = app_host->request_shutdown();
  EXPECT_TRUE(shutdown.has_value());
  runner.join();
  EXPECT_EQ(exit_code.load(), qcore::host::kExitClean);
  std::filesystem::remove_all(root, ignored);
}

#endif  // _WIN32
