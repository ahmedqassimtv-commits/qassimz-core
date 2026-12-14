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

#include <array>
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

#include "detail/utf8.hpp"
#include "qcore/build_info.hpp"
#include "qcore/json/json.hpp"
#include "qcore/security/crypto.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/signature.hpp"
#include "signature_test_seam.hpp"
#include "supervision_policy.hpp"
#include "worker_manifest.hpp"

namespace {

// How long a test waits for the host to reach `running`.
//
// A mapped-host navigation that FAILS takes about ten seconds to report: the
// fallback navigation is attempted at :15 and its completion arrives at :25,
// measured both on the owner's machine and on the CI runner. The host still
// reaches `running` in that case - on_ready fires from the failure path - so a
// ten-second budget turns a real, reportable failure into "did not reach
// running", which names nothing. This budget is large enough to observe the
// real outcome and still fails by name rather than hanging (the ctest timeout
// is 180 s).
// ORDER F, corrected: the ready wait outlasts the host's 20 s startup deadline,
// so a stalled start reports the deadline's own verdict (with the hop) rather than
// this wait expiring first. Publication is separate and short.
constexpr std::chrono::milliseconds kHostReadyBudget{25000};
constexpr int kStartupPublishSeconds = 15;
constexpr int kStartupRunningSeconds = 25;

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

// ---- worker manifest verification (Phase 06 Step 3) -------------
// Portable: the manifest gate is pure byte verification (JSON
// shape, SHA-256, Ed25519 through the test-key seam, rollback
// guard), so it runs on Linux and Windows alike.

namespace security_errors = qcore::security::errors;

std::string digest_hex(const qcore::security::sha256_digest& digest) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string out;
  out.resize(digest.size() * 2U);
  for (std::size_t i = 0; i < digest.size(); ++i) {
    const unsigned byte = static_cast<unsigned>(digest[i]);
    out[2U * i] = kDigits[(byte >> 4U) & 0x0FU];
    out[2U * i + 1U] = kDigits[byte & 0x0FU];
  }
  return out;
}

std::vector<std::uint8_t> manifest_bytes_for(
    std::uint64_t version, std::span<const std::uint8_t> exe_bytes) {
  const auto digest = qcore::security::sha256(exe_bytes);
  const std::string text =
      qcore::json::value::object(
          {{"version", qcore::json::value::unsigned_integer(version)},
           {"sha256",
            qcore::json::value::string(digest_hex(digest.value()))}})
          .to_string();
  return std::vector<std::uint8_t>(text.begin(), text.end());
}

std::vector<std::uint8_t> sign_manifest(
    const qcore::security::testing::test_keypair& keys,
    std::uint64_t version, const std::vector<std::uint8_t>& manifest) {
  const auto sig = qcore::security::testing::sign_test_payload(
      keys, detail::kWorkerManifestPayloadType, version, manifest);
  const qcore::security::ed25519_signature bytes = sig.value();
  return std::vector<std::uint8_t>(bytes.begin(), bytes.end());
}

// Test verifier: test-key verify_and_commit over the launch
// adapter, mirroring the production default's shape.
detail::manifest_verifier_fn test_verifier(
    const qcore::security::testing::test_keypair& keys,
    qcore::security::rollback_guard& guard) {
  return [&keys, &guard](
             const qcore::security::signed_payload_request& request) {
    detail::launch_rollback_guard launch_guard(guard);
    return qcore::security::testing::verify_and_commit_with_test_key(
        request, keys.public_key, launch_guard,
        [] { return qcore::result<void>::ok(); });
  };
}

constexpr std::array<std::uint8_t, 8> kExeBytes{0x4DU, 0x5AU, 0x90U,
                                                0x00U, 0x03U, 0x00U,
                                                0x00U, 0x00U};

// Catches a manifest gate that rejects the installed worker on
// its second launch (strict-greater rollback semantics applied
// to launch re-verification) or that fails to commit the
// version at all.
TEST(WorkerManifest, ValidManifestVerifiesAndRelaunchAccepted) {
  qcore::security::testing::test_keypair keys;
  ASSERT_TRUE(qcore::security::testing::generate_test_keypair(keys));
  qcore::security::in_memory_rollback_guard guard;
  const auto manifest = manifest_bytes_for(2, kExeBytes);
  const auto sig = sign_manifest(keys, 2, manifest);

  const auto first = detail::verify_worker_manifest(
        detail::worker_manifest_inputs{manifest, sig, kExeBytes}, test_verifier(keys, guard));
  ASSERT_TRUE(first.has_value()) << first.error().to_string();
  EXPECT_EQ(guard.highest_seen(detail::kWorkerManifestPayloadType)
                .value(),
            2U);

  // Same installed version, next host start: still verifies.
  const auto second = detail::verify_worker_manifest(
        detail::worker_manifest_inputs{manifest, sig, kExeBytes}, test_verifier(keys, guard));
  EXPECT_TRUE(second.has_value()) << second.error().to_string();
  EXPECT_EQ(guard.highest_seen(detail::kWorkerManifestPayloadType)
                .value(),
            2U);
}

// Catches a manifest gate that trusts the manifest's hash field
// without the signature: a manifest signed by an unpinned key
// must be rejected and must not commit its version.
TEST(WorkerManifest, WrongManifestSignatureRejected) {
  qcore::security::testing::test_keypair pinned;
  qcore::security::testing::test_keypair attacker;
  ASSERT_TRUE(qcore::security::testing::generate_test_keypair(pinned));
  ASSERT_TRUE(qcore::security::testing::generate_test_keypair(attacker));
  qcore::security::in_memory_rollback_guard guard;
  const auto manifest = manifest_bytes_for(1, kExeBytes);
  const auto forged = sign_manifest(attacker, 1, manifest);

  const auto outcome = detail::verify_worker_manifest(
        detail::worker_manifest_inputs{manifest, forged, kExeBytes}, test_verifier(pinned, guard));
  ASSERT_FALSE(outcome.has_value());
  EXPECT_EQ(outcome.error().code,
            security_errors::kSecuritySignatureInvalid);
  EXPECT_EQ(guard.highest_seen(detail::kWorkerManifestPayloadType)
                .value(),
            0U);
}

// Catches a swapped worker executable passing under a genuine
// manifest for a different binary — and a hash-mismatched
// manifest consuming its version number.
TEST(WorkerManifest, ManifestShaMismatchRejected) {
  qcore::security::testing::test_keypair keys;
  ASSERT_TRUE(qcore::security::testing::generate_test_keypair(keys));
  qcore::security::in_memory_rollback_guard guard;
  const std::vector<std::uint8_t> other_exe{0x01U, 0x02U, 0x03U};
  const auto manifest = manifest_bytes_for(3, other_exe);
  const auto sig = sign_manifest(keys, 3, manifest);

  const auto outcome = detail::verify_worker_manifest(
        detail::worker_manifest_inputs{manifest, sig, kExeBytes}, test_verifier(keys, guard));
  ASSERT_FALSE(outcome.has_value());
  EXPECT_EQ(outcome.error().code,
            security_errors::kSecuritySignatureInvalid);
  EXPECT_EQ(guard.highest_seen(detail::kWorkerManifestPayloadType)
                .value(),
            0U)
      << "a hash-mismatched manifest must not consume its version";
}

// Catches a downgrade attack: after version 2 launched, a
// genuinely signed version 1 manifest (old, vulnerable worker)
// must be refused as a rollback.
TEST(WorkerManifest, RolledBackManifestVersionRejected) {
  qcore::security::testing::test_keypair keys;
  ASSERT_TRUE(qcore::security::testing::generate_test_keypair(keys));
  qcore::security::in_memory_rollback_guard guard;

  const auto manifest_v2 = manifest_bytes_for(2, kExeBytes);
  const auto sig_v2 = sign_manifest(keys, 2, manifest_v2);
  ASSERT_TRUE(detail::verify_worker_manifest(
                  detail::worker_manifest_inputs{manifest_v2, sig_v2,
                                                 kExeBytes},
                  test_verifier(keys, guard))
                  .has_value());

  const auto manifest_v1 = manifest_bytes_for(1, kExeBytes);
  const auto sig_v1 = sign_manifest(keys, 1, manifest_v1);
  const auto outcome = detail::verify_worker_manifest(
      detail::worker_manifest_inputs{manifest_v1, sig_v1, kExeBytes},
      test_verifier(keys, guard));
  ASSERT_FALSE(outcome.has_value());
  EXPECT_EQ(outcome.error().code,
            security_errors::kSecurityRollbackRejected);
}

// Catches a lenient manifest parser: extra keys, missing keys,
// version 0, fractional versions, bad hex, and short signatures
// are all malformed for a machine-generated manifest and must
// fail closed.
TEST(WorkerManifest, MalformedManifestRejected) {
  qcore::security::testing::test_keypair keys;
  ASSERT_TRUE(qcore::security::testing::generate_test_keypair(keys));
  qcore::security::in_memory_rollback_guard guard;
  const auto good = manifest_bytes_for(1, kExeBytes);
  const auto sig = sign_manifest(keys, 1, good);
  const auto verifier = test_verifier(keys, guard);
  const auto as_bytes = [](const std::string& text) {
    return std::vector<std::uint8_t>(text.begin(), text.end());
  };

  const std::vector<std::vector<std::uint8_t>> malformed = {
      as_bytes(R"({"version":1,"sha256":"00","extra":true})"),
      as_bytes(R"({"version":1})"),
      as_bytes(R"({"sha256":"00"})"),
      as_bytes(R"({"version":0,"sha256":"00"})"),
      as_bytes(R"({"version":1.5,"sha256":"00"})"),
      as_bytes(R"({"version":1,"sha256":"zzzz"})"),
      as_bytes("not json"),
      as_bytes(""),
  };
  for (const auto& bytes : malformed) {
    const auto outcome =
        detail::verify_worker_manifest(
        detail::worker_manifest_inputs{bytes, sig, kExeBytes}, verifier);
    EXPECT_FALSE(outcome.has_value());
    EXPECT_EQ(outcome.error().code,
              security_errors::kSecuritySignatureInvalid);
  }
  const std::vector<std::uint8_t> short_sig(63U, 0U);
  const auto short_outcome = detail::verify_worker_manifest(
        detail::worker_manifest_inputs{good, short_sig, kExeBytes}, verifier);
  ASSERT_FALSE(short_outcome.has_value());
  EXPECT_EQ(short_outcome.error().code,
            security_errors::kSecuritySignatureInvalid);
  EXPECT_EQ(guard.highest_seen(detail::kWorkerManifestPayloadType)
                .value(),
            0U);
}

}  // namespace

#ifdef _WIN32

#include <atomic>
#include <cctype>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <future>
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
         "qassimz-ipc-worker-test.exe";
}

// A per-test WebView2 user-data folder.
//
// Without an override the host derives the profile from app_id:
// %LOCALAPPDATA%\QASSIMZ.Test\host\WebView2. Every host test in this
// binary uses app_id "QASSIMZ.Test", nothing wipes that folder, and each
// ctest entry is its own process, so each test's teardown walked a profile
// tree that the earlier test processes had built up.
//
// That tree is what window::save_state() was paying for: the save secures
// the state file's parent directory, %LOCALAPPDATA%\QASSIMZ.Test\host, and
// securing a directory re-applies the DACL to every child at every depth,
// so the walk covered the whole profile. Its cost is O(files), it has no
// deadline of its own, and on a loaded runner it crossed the 15 s teardown
// watchdog deadline: the intermittent `teardown watchdog fired ...
// step=save_state` failure (REG-196). With the profile under the test's own
// temp directory the state file's parent holds one file, and teardown stops
// depending on what earlier tests left behind.
//
// The directory name comes from the running test, so every test (and every
// ctest entry, in or out of parallel) gets its own folder and nothing has
// to be kept in sync by hand. Removed on scope exit, so a test that fails
// before its own cleanup still leaves nothing behind.
class scoped_webview_profile {
 public:
  scoped_webview_profile() {
    const ::testing::TestInfo* info =
        ::testing::UnitTest::GetInstance()->current_test_info();
    std::string name =
        info != nullptr ? std::string(info->name()) : std::string("unknown");
    for (char& c : name) {
      if (std::isalnum(static_cast<unsigned char>(c)) == 0) {
        c = '-';
      }
    }
    dir_ = std::filesystem::temp_directory_path() /
           ("qassimz-wv2-" + name + "-" +
            std::to_string(
                static_cast<unsigned long>(::GetCurrentProcessId())));
    std::error_code ignored;
    std::filesystem::remove_all(dir_, ignored);
  }
  // REG-196: the constructor throws on purpose — a guard that cannot make its
  // directory should fail loudly — and the destructor does not. It catches
  // everything, because a cleanup path has nowhere to report to and its only
  // alternative is terminating the process. The error_code overload suppresses
  // filesystem errors, not an allocation failure while building the path, and
  // an implicitly noexcept destructor would turn that into std::terminate.
  ~scoped_webview_profile() noexcept {
    try {
      std::error_code ignored;
      std::filesystem::remove_all(dir_, ignored);
    } catch (...) {
      // Nothing to report to, and nothing worth terminating for. The return is
      // what keeps the catch non-empty for bugprone-empty-catch: a comment is
      // not a statement. It is the same statement the cleanup helper in
      // test_fonts_index.cpp uses, so the family reads the same way, and in a
      // destructor it says the body is finished rather than pretending to do
      // something.
      return;
    }
  }
  scoped_webview_profile(const scoped_webview_profile&) = delete;
  scoped_webview_profile& operator=(const scoped_webview_profile&) = delete;
  scoped_webview_profile(scoped_webview_profile&&) = delete;
  scoped_webview_profile& operator=(scoped_webview_profile&&) = delete;

  [[nodiscard]] const std::filesystem::path& path() const { return dir_; }

 private:
  std::filesystem::path dir_;
};

std::unique_ptr<worker_supervisor> make_supervisor(
    const std::vector<std::pair<std::string, std::string>>& extra_env) {
  worker_supervisor_options options;
  options.worker_exe = worker_exe_path();
  // The test worker is unsigned: Step 2 tests run the
  // pre-Step-3 posture explicitly. The signature gates have
  // their own tests below.
  options.require_signed_worker = false;
  options.extra_env = extra_env;
  auto made = worker_supervisor::create(std::move(options));
  if (!made.has_value()) {
    return nullptr;
  }
  return std::move(made).take_value();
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

  // The recorded outcome, or a sentinel error result when the
  // callback never fired. Tests assert on this instead of
  // dereferencing the optional directly (clang-tidy cannot see
  // through the ASSERT that guards it).
  qcore::result<std::vector<std::uint8_t>> result_or_sentinel() {
    std::lock_guard<std::mutex> lock(mutex);
    return outcome.value_or(
        qcore::result<std::vector<std::uint8_t>>::err(
            qcore::make_error(qcore::errors::kInternal,
                              "call callback never fired", "test")));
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
  ASSERT_FALSE(probe.result_or_sentinel().has_value());
  EXPECT_EQ(probe.result_or_sentinel().error().code,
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
  ASSERT_TRUE(ping.result_or_sentinel().has_value())
      << ping.result_or_sentinel().error().to_string();
  EXPECT_EQ(ping.result_or_sentinel().value(),
            std::vector<std::uint8_t>{'x'});

  EXPECT_TRUE(supervisor->stop().has_value());
}

// Catches a supervisor that waits forever for a handshake that
// never completes instead of surfacing kIpcTimeout.
TEST(WorkerSupervisor, WorkerNeverHandshakesTimesOut) {
  worker_supervisor_options options;
  options.worker_exe = worker_exe_path();
  options.require_signed_worker = false;  // unsigned test worker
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
  options.require_signed_worker = false;  // unsigned test worker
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
  options.require_signed_worker = false;  // unsigned test worker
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
  options.require_signed_worker = false;  // unsigned test worker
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
  // demo.delay_ms with 30000: the request stays in flight for
  // 30 s unless stop() cancels it, so the outcome cannot depend
  // on machine speed (demo.delay's fixed 300 ms window could —
  // run #192's analyzed build lost that race).
  const std::uint32_t delay_ms = 30000;
  supervisor->call(
      "demo.delay_ms",
      {static_cast<std::uint8_t>(delay_ms & 0xFFU),
       static_cast<std::uint8_t>((delay_ms >> 8U) & 0xFFU),
       static_cast<std::uint8_t>((delay_ms >> 16U) & 0xFFU),
       static_cast<std::uint8_t>((delay_ms >> 24U) & 0xFFU)},
      probe.callback());
  // Prove the request is actually in flight (sent on the
  // channel, awaiting its reply) before stopping: call() only
  // enqueues, so without this wait stop() could run before
  // anything reached the pipe and the test would prove nothing.
  const auto inflight_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (supervisor->pending_requests_for_test() == 0 &&
         std::chrono::steady_clock::now() < inflight_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ASSERT_GE(supervisor->pending_requests_for_test(), 1U)
      << "request never reached the channel";
  const auto started = std::chrono::steady_clock::now();
  EXPECT_TRUE(supervisor->stop().has_value());
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - started);
  EXPECT_LT(elapsed, 5000ms);

  ASSERT_TRUE(probe.wait(5000ms));
  EXPECT_EQ(probe.calls, 1);
  ASSERT_FALSE(probe.result_or_sentinel().has_value());
  EXPECT_EQ(probe.result_or_sentinel().error().code,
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
  EXPECT_FALSE(probe.result_or_sentinel().has_value());
  EXPECT_EQ(probe.result_or_sentinel().error().code,
            ipc_errors::kIpcNotConnected);

  ASSERT_TRUE(supervisor->start().has_value());
  EXPECT_FALSE(supervisor->start().has_value())
      << "second start() while running must be rejected";
  EXPECT_TRUE(supervisor->stop().has_value());
  EXPECT_TRUE(supervisor->stop().has_value())
      << "stop() must be idempotent";
}

// ---- pre-launch binary verification (Phase 06 Step 3) ----------

qcore::security::sha256_digest dummy_thumbprint() {
  qcore::security::sha256_digest digest{};
  digest.fill(0xA5U);
  return digest;
}

// Catches a supervisor that launches an unsigned worker binary:
// with a pinned thumbprint the real (unsigned) test worker must
// be refused before spawn — terminal failed, security error,
// no PID, no restart loop.
TEST(WorkerSupervisor, UnsignedWorkerRejected) {
  qcore::security::in_memory_rollback_guard guard;
  worker_supervisor_options options;
  options.worker_exe = worker_exe_path();
  options.worker_signer_thumbprint = dummy_thumbprint();
  options.rollback_guard = &guard;
  auto made = worker_supervisor::create(std::move(options));
  ASSERT_TRUE(made.has_value()) << made.error().to_string();
  auto supervisor = std::move(made).take_value();

  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(10000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  EXPECT_EQ(outcome.value().state, worker_state::failed);
  EXPECT_EQ(outcome.value().worker_pid, 0U);
  EXPECT_EQ(outcome.value().restart_count, 0U);
  const int code = last_error_code(*supervisor);
  // Order 52: the build pin is configured and the unsigned test
  // worker's digest does not match it, and Authenticode does not
  // vouch either — the reported root is the integrity mismatch
  // (the Authenticode failure is what closed the signature path).
  EXPECT_EQ(code,
            qcore::security::errors::kSecurityWorkerIntegrityMismatch)
      << "an unsigned, unpinned worker must fail the integrity "
         "gate specifically";

  std::this_thread::sleep_for(500ms);
  EXPECT_EQ(supervisor->status().state, worker_state::failed);
  EXPECT_EQ(supervisor->status().restart_count, 0U)
      << "verification failure must not consume restart budget";
  EXPECT_TRUE(supervisor->stop().has_value());
}

// Catches a supervisor that treats a missing signer pin as
// "no check needed": without a thumbprint the launch fails
// closed and spawns nothing. Order 52: the build digest pin is
// the configured trust root, the test worker does not match it,
// and no signature vouches — so the fail-closed error is the
// integrity mismatch (kSecurityNotConfigured remains for builds
// with no pin configured at all).
TEST(WorkerSupervisor, SignerThumbprintNotConfiguredFailsClosed) {
  qcore::security::in_memory_rollback_guard guard;
  worker_supervisor_options options;
  options.worker_exe = worker_exe_path();
  options.rollback_guard = &guard;
  auto made = worker_supervisor::create(std::move(options));
  ASSERT_TRUE(made.has_value()) << made.error().to_string();
  auto supervisor = std::move(made).take_value();

  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(10000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  EXPECT_EQ(outcome.value().state, worker_state::failed);
  EXPECT_EQ(outcome.value().worker_pid, 0U);
  EXPECT_EQ(last_error_code(*supervisor),
            security_errors::kSecurityWorkerIntegrityMismatch);
  EXPECT_TRUE(supervisor->stop().has_value());
}

// Catches a supervisor that launches when the signed manifest
// is absent: with Authenticode accepted (seam), the missing
// worker-manifest.json is a terminal, named failure.
TEST(WorkerSupervisor, ManifestMissingRejected) {
  qcore::security::in_memory_rollback_guard guard;
  worker_supervisor_options options;
  options.worker_exe = worker_exe_path();
  options.worker_signer_thumbprint = dummy_thumbprint();
  options.rollback_guard = &guard;
  options.authenticode_verifier =
      [](const std::filesystem::path&) {
        return qcore::result<void>::ok();
      };
  auto made = worker_supervisor::create(std::move(options));
  ASSERT_TRUE(made.has_value()) << made.error().to_string();
  auto supervisor = std::move(made).take_value();

  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(10000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  EXPECT_EQ(outcome.value().state, worker_state::failed);
  EXPECT_EQ(outcome.value().worker_pid, 0U);
  EXPECT_EQ(last_error_code(*supervisor), qcore::errors::kNotFound);
  EXPECT_NE(outcome.value()
                .last_error.value_or(qcore::error{})
                .message.find("worker-manifest"),
            std::string::npos);
  EXPECT_TRUE(supervisor->stop().has_value());
}

// Catches a verification gate wired so tightly that a properly
// signed worker cannot launch (or cannot relaunch): with a
// test-signed manifest beside a copied worker exe and the
// Authenticode seam accepting, the worker reaches running,
// commits manifest version 1, and a second supervisor cycle
// launches it again.
TEST(WorkerSupervisor, SignedWorkerLaunches) {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() /
      ("qassimz-ws-signed-" +
       std::to_string(
           static_cast<unsigned long>(::GetCurrentProcessId())));
  std::error_code ignored;
  std::filesystem::remove_all(dir, ignored);
  std::filesystem::create_directories(dir);
  const std::filesystem::path exe_copy = dir / "qassimz-ipc-worker.exe";
  std::filesystem::copy_file(worker_exe_path(), exe_copy, ignored);
  ASSERT_FALSE(ignored) << "could not copy the worker exe";

  std::vector<std::uint8_t> exe_bytes;
  {
    std::ifstream in(exe_copy, std::ios::binary);
    exe_bytes.assign(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
  }
  ASSERT_FALSE(exe_bytes.empty());

  qcore::security::testing::test_keypair keys;
  ASSERT_TRUE(qcore::security::testing::generate_test_keypair(keys));
  const auto manifest = manifest_bytes_for(1, exe_bytes);
  const auto sig = sign_manifest(keys, 1, manifest);
  {
    std::ofstream out(dir / "worker-manifest.json",
                      std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(manifest.data()),
              static_cast<std::streamsize>(manifest.size()));
    std::ofstream sig_out(dir / "worker-manifest.sig",
                          std::ios::binary | std::ios::trunc);
    sig_out.write(reinterpret_cast<const char*>(sig.data()),
                  static_cast<std::streamsize>(sig.size()));
  }

  qcore::security::in_memory_rollback_guard guard;
  const auto make_signed = [&]() {
    worker_supervisor_options options;
    options.worker_exe = exe_copy;
    options.worker_signer_thumbprint = dummy_thumbprint();
    options.authenticode_verifier =
        [](const std::filesystem::path&) {
          return qcore::result<void>::ok();
        };
    options.manifest_verifier = test_verifier(keys, guard);
    auto made = worker_supervisor::create(std::move(options));
    return made.has_value() ? std::move(made).take_value() : nullptr;
  };

  auto supervisor = make_signed();
  ASSERT_NE(supervisor, nullptr);
  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(15000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  ASSERT_EQ(outcome.value().state, worker_state::running)
      << outcome.value().last_error.value_or(qcore::error{}).message;
  EXPECT_EQ(guard.highest_seen(detail::kWorkerManifestPayloadType)
                .value(),
            1U);
  EXPECT_TRUE(supervisor->stop().has_value());

  auto second = make_signed();
  ASSERT_NE(second, nullptr);
  ASSERT_TRUE(second->start().has_value());
  const auto second_outcome = second->wait_first_outcome(15000ms);
  ASSERT_TRUE(second_outcome.has_value())
      << second_outcome.error().to_string();
  EXPECT_EQ(second_outcome.value().state, worker_state::running)
      << "the same signed worker version must relaunch";
  EXPECT_TRUE(second->stop().has_value());
  std::filesystem::remove_all(dir, ignored);
}

// Order 52: stages a worker exe copy with a test-signed manifest
// in a fresh temp dir; returns the exe path and its bytes.
struct StagedWorker {
  std::filesystem::path dir;
  std::filesystem::path exe;
  std::vector<std::uint8_t> exe_bytes;
  qcore::security::testing::test_keypair keys;
};

void StageWorkerWithManifest(const char* tag, StagedWorker& staged) {
  staged.dir = std::filesystem::temp_directory_path() /
               (std::string("qassimz-ws-") + tag + "-" +
                std::to_string(
                    static_cast<unsigned long>(::GetCurrentProcessId())));
  std::error_code ignored;
  std::filesystem::remove_all(staged.dir, ignored);
  std::filesystem::create_directories(staged.dir);
  staged.exe = staged.dir / "qassimz-ipc-worker.exe";
  std::filesystem::copy_file(worker_exe_path(), staged.exe, ignored);
  std::ifstream in(staged.exe, std::ios::binary);
  staged.exe_bytes.assign(std::istreambuf_iterator<char>(in),
                          std::istreambuf_iterator<char>());
  qcore::security::testing::generate_test_keypair(staged.keys);
  const auto manifest = manifest_bytes_for(1, staged.exe_bytes);
  const auto sig = sign_manifest(staged.keys, 1, manifest);
  std::ofstream out(staged.dir / "worker-manifest.json",
                    std::ios::binary | std::ios::trunc);
  out.write(reinterpret_cast<const char*>(manifest.data()),
            static_cast<std::streamsize>(manifest.size()));
  std::ofstream sig_out(staged.dir / "worker-manifest.sig",
                        std::ios::binary | std::ios::trunc);
  sig_out.write(reinterpret_cast<const char*>(sig.data()),
                static_cast<std::streamsize>(sig.size()));
}

// Order 52: a worker whose SHA-256 matches the pin launches with
// no Authenticode thumbprint and no verifier injected — the
// content hash is the trust root.
TEST(WorkerSupervisor, Order52_DigestMatchStartsWorker) {
  StagedWorker staged;
  StageWorkerWithManifest("pin-match", staged);
  ASSERT_FALSE(staged.exe_bytes.empty());
  const auto digest = qcore::security::sha256(staged.exe_bytes);
  ASSERT_TRUE(digest.has_value());

  qcore::security::in_memory_rollback_guard guard;
  worker_supervisor_options options;
  options.worker_exe = staged.exe;
  options.worker_digest_pin = digest.value();
  options.manifest_verifier = test_verifier(staged.keys, guard);
  auto made = worker_supervisor::create(std::move(options));
  ASSERT_TRUE(made.has_value()) << made.error().to_string();
  auto supervisor = std::move(made).take_value();

  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(15000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  EXPECT_EQ(outcome.value().state, worker_state::running)
      << outcome.value().last_error.value_or(qcore::error{}).message;
  EXPECT_TRUE(supervisor->stop().has_value());
  std::error_code ignored;
  std::filesystem::remove_all(staged.dir, ignored);
}

// Order 52: one flipped byte breaks the pin and no signature
// vouches (no thumbprint, no verifier) — rejected with
// kSecurityWorkerIntegrityMismatch, worker never spawns.
TEST(WorkerSupervisor, Order52_FlippedByteRejected) {
  StagedWorker staged;
  StageWorkerWithManifest("pin-flip", staged);
  ASSERT_FALSE(staged.exe_bytes.empty());
  const auto digest = qcore::security::sha256(staged.exe_bytes);
  ASSERT_TRUE(digest.has_value());
  {
    std::fstream file(staged.exe,
                      std::ios::binary | std::ios::in | std::ios::out);
    ASSERT_TRUE(file.good());
    file.seekp(64);
    char byte = 0;
    file.read(&byte, 1);
    file.seekp(64);
    const char flipped = static_cast<char>(byte ^ 0xFF);
    file.write(&flipped, 1);
  }

  qcore::security::in_memory_rollback_guard guard;
  worker_supervisor_options options;
  options.worker_exe = staged.exe;
  options.worker_digest_pin = digest.value();
  options.manifest_verifier = test_verifier(staged.keys, guard);
  auto made = worker_supervisor::create(std::move(options));
  ASSERT_TRUE(made.has_value()) << made.error().to_string();
  auto supervisor = std::move(made).take_value();

  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(10000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  EXPECT_EQ(outcome.value().state, worker_state::failed);
  EXPECT_EQ(outcome.value().worker_pid, 0U);
  EXPECT_EQ(last_error_code(*supervisor),
            security_errors::kSecurityWorkerIntegrityMismatch);
  EXPECT_TRUE(supervisor->stop().has_value());
  std::error_code ignored;
  std::filesystem::remove_all(staged.dir, ignored);
}

// Order 52: a missing worker file is rejected before either
// trust root is consulted.
TEST(WorkerSupervisor, Order52_MissingWorkerFileRejected) {
  qcore::security::in_memory_rollback_guard guard;
  worker_supervisor_options options;
  options.worker_exe = std::filesystem::temp_directory_path() /
                       "qassimz-order52-no-such-worker.exe";
  options.worker_digest_pin =
      std::array<std::uint8_t, 32>{0x01U};
  options.rollback_guard = &guard;
  auto made = worker_supervisor::create(std::move(options));
  ASSERT_TRUE(made.has_value()) << made.error().to_string();
  auto supervisor = std::move(made).take_value();

  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(10000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  EXPECT_EQ(outcome.value().state, worker_state::failed);
  EXPECT_EQ(outcome.value().worker_pid, 0U);
  EXPECT_TRUE(outcome.value().last_error.has_value());
  EXPECT_TRUE(supervisor->stop().has_value());
}

// Order 52: the signature path still accepts a worker when the
// pin does not match (a future certificate needs no code change).
TEST(WorkerSupervisor, Order52_SignaturePathAcceptsWhenPinMismatches) {
  StagedWorker staged;
  StageWorkerWithManifest("pin-sigpath", staged);
  ASSERT_FALSE(staged.exe_bytes.empty());

  qcore::security::in_memory_rollback_guard guard;
  worker_supervisor_options options;
  options.worker_exe = staged.exe;
  options.worker_digest_pin =
      std::array<std::uint8_t, 32>{0x02U};
  options.worker_signer_thumbprint = dummy_thumbprint();
  options.authenticode_verifier =
      [](const std::filesystem::path&) {
        return qcore::result<void>::ok();
      };
  options.manifest_verifier = test_verifier(staged.keys, guard);
  auto made = worker_supervisor::create(std::move(options));
  ASSERT_TRUE(made.has_value()) << made.error().to_string();
  auto supervisor = std::move(made).take_value();

  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(15000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  EXPECT_EQ(outcome.value().state, worker_state::running)
      << outcome.value().last_error.value_or(qcore::error{}).message;
  EXPECT_TRUE(supervisor->stop().has_value());
  std::error_code ignored;
  std::filesystem::remove_all(staged.dir, ignored);
}

// Manifest-conditional: stages only the worker exe copy, no
// manifest pair beside it — the shape a digest-pinned release
// build ships today.
void StageWorkerExeOnly(const char* tag, StagedWorker& staged) {
  staged.dir = std::filesystem::temp_directory_path() /
               (std::string("qassimz-ws-") + tag + "-" +
                std::to_string(
                    static_cast<unsigned long>(::GetCurrentProcessId())));
  std::error_code ignored;
  std::filesystem::remove_all(staged.dir, ignored);
  std::filesystem::create_directories(staged.dir);
  staged.exe = staged.dir / "qassimz-ipc-worker.exe";
  std::filesystem::copy_file(worker_exe_path(), staged.exe, ignored);
  std::ifstream in(staged.exe, std::ios::binary);
  staged.exe_bytes.assign(std::istreambuf_iterator<char>(in),
                          std::istreambuf_iterator<char>());
}

// Manifest-conditional: a digest match with no manifest shipped
// launches on the pin alone (the production shape: rollback
// guard set, no verifier injected).
TEST(WorkerSupervisor, ManifestConditional_DigestMatchNoManifestLaunches) {
  StagedWorker staged;
  StageWorkerExeOnly("pin-nomanifest", staged);
  ASSERT_FALSE(staged.exe_bytes.empty());
  const auto digest = qcore::security::sha256(staged.exe_bytes);
  ASSERT_TRUE(digest.has_value());

  qcore::security::in_memory_rollback_guard guard;
  worker_supervisor_options options;
  options.worker_exe = staged.exe;
  options.worker_digest_pin = digest.value();
  options.rollback_guard = &guard;
  auto made = worker_supervisor::create(std::move(options));
  ASSERT_TRUE(made.has_value()) << made.error().to_string();
  auto supervisor = std::move(made).take_value();

  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(15000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  EXPECT_EQ(outcome.value().state, worker_state::running)
      << outcome.value().last_error.value_or(qcore::error{}).message;
  EXPECT_TRUE(supervisor->stop().has_value());
  std::error_code ignored;
  std::filesystem::remove_all(staged.dir, ignored);
}

// Manifest-conditional: a digest mismatch with no manifest is
// still the integrity failure — the conditional gate never
// rescues a worker no trust root vouched for.
TEST(WorkerSupervisor, ManifestConditional_DigestMismatchNoManifestRejected) {
  StagedWorker staged;
  StageWorkerExeOnly("pin-nomanifest-bad", staged);
  ASSERT_FALSE(staged.exe_bytes.empty());

  qcore::security::in_memory_rollback_guard guard;
  worker_supervisor_options options;
  options.worker_exe = staged.exe;
  options.worker_digest_pin = std::array<std::uint8_t, 32>{0x03U};
  options.rollback_guard = &guard;
  auto made = worker_supervisor::create(std::move(options));
  ASSERT_TRUE(made.has_value()) << made.error().to_string();
  auto supervisor = std::move(made).take_value();

  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(10000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  EXPECT_EQ(outcome.value().state, worker_state::failed);
  EXPECT_EQ(outcome.value().worker_pid, 0U);
  EXPECT_EQ(last_error_code(*supervisor),
            security_errors::kSecurityWorkerIntegrityMismatch);
  EXPECT_TRUE(supervisor->stop().has_value());
  std::error_code ignored;
  std::filesystem::remove_all(staged.dir, ignored);
}

// Manifest-conditional: a manifest that is present is verified
// exactly as before, and the rollback guard commits the version
// — the conditional gate skips only an absent manifest.
TEST(WorkerSupervisor, ManifestConditional_PresentManifestVerifiedAndGuardCommits) {
  StagedWorker staged;
  StageWorkerWithManifest("pin-manifest-present", staged);
  ASSERT_FALSE(staged.exe_bytes.empty());
  const auto digest = qcore::security::sha256(staged.exe_bytes);
  ASSERT_TRUE(digest.has_value());

  qcore::security::in_memory_rollback_guard guard;
  worker_supervisor_options options;
  options.worker_exe = staged.exe;
  options.worker_digest_pin = digest.value();
  options.manifest_verifier = test_verifier(staged.keys, guard);
  auto made = worker_supervisor::create(std::move(options));
  ASSERT_TRUE(made.has_value()) << made.error().to_string();
  auto supervisor = std::move(made).take_value();

  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(15000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  EXPECT_EQ(outcome.value().state, worker_state::running)
      << outcome.value().last_error.value_or(qcore::error{}).message;
  EXPECT_EQ(guard.highest_seen(detail::kWorkerManifestPayloadType)
                .value(),
            1U);
  EXPECT_TRUE(supervisor->stop().has_value());
  std::error_code ignored;
  std::filesystem::remove_all(staged.dir, ignored);
}

// Order 52 / A-02 / D6: the unsigned development override is compiled privately
// into qcore-host and exposed out-of-line via allow_unsigned_worker_compiled().
// The release policy is read out-of-line via qcore::build_type(): any release
// build MUST return false unconditionally, independent of CMake options.
TEST(WorkerSupervisor, Order52_UnsignedOverrideCompiledOutInRelease) {
  const std::string build = qcore::build_type();
  const bool is_release =
      (build == "Release" || build == "RelWithDebInfo" ||
       build == "MinSizeRel");
  if (is_release) {
    EXPECT_FALSE(worker_supervisor::allow_unsigned_worker_compiled())
        << "unsigned worker override must never be compiled in " << build;
    return;
  }
#if QASSIMZ_EXPECT_UNSIGNED_WORKER
  EXPECT_TRUE(worker_supervisor::allow_unsigned_worker_compiled());
#else
  EXPECT_FALSE(worker_supervisor::allow_unsigned_worker_compiled());
#endif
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

  scoped_webview_profile profile;
  qcore::host::host_options options;
  options.app_id = "QASSIMZ.Test";
  options.webview.user_data_folder = profile.path();
  options.storage_root = root;
  options.enable_worker = true;
  options.worker_exe_path = worker_exe_path();
  // Unsigned test worker: the Step 3 signature gates are
  // covered by their own tests; this test is about the lock.
  options.require_signed_worker = false;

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
      std::chrono::steady_clock::now() + kHostReadyBudget;
  while (std::chrono::steady_clock::now() < running_deadline) {
    if (app_host->current_state() ==
        qcore::host::lifecycle_state::running) {
      reached_running = true;
      break;
    }
    std::this_thread::sleep_for(10ms);
  }
  EXPECT_TRUE(reached_running)
      << "host did not reach running within "
      << std::chrono::duration_cast<std::chrono::seconds>(kHostReadyBudget)
             .count()
      << " s";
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
  // result_or_sentinel() returns by value: hold it in a named
  // local before taking value(), or the reference dangles into
  // the temporary (run #174: ASan stack-use-after-scope, empty
  // payload read from dead stack).
  const auto outcome_value = probe.result_or_sentinel();
  ASSERT_TRUE(outcome_value.has_value())
      << outcome_value.error().to_string();
  // Reference into the named local above, which outlives this
  // scope — not into a temporary.
  const std::vector<std::uint8_t>& payload = outcome_value.value();
  ASSERT_FALSE(payload.empty()) << "demo.spawn returned no payload";
  const std::string answer(payload.begin(), payload.end());
  // Pin the exact code: 1816 (ERROR_NOT_ENOUGH_QUOTA) is what
  // the job's active-process limit produces. Any other
  // "blocked:<n>" is a probe failure, not evidence of the ban.
  EXPECT_EQ(answer, "blocked:1816")
      << "worker spawned a child inside its job: " << answer;
  EXPECT_EQ(probe.calls, 1) << "demo.spawn answered more than once";

  // Direct evidence the limit is enforced: the identity of
  // the job's members, not their count. The worker is a
  // console application, so csrss creates a console host
  // (conhost.exe) for it and that host inherits the job — the
  // job legitimately holds two processes. conhost.exe is not
  // spawned by the worker and is not subject to
  // JOB_OBJECT_LIMIT_ACTIVE_PROCESS, so it does not weaken
  // the ban; do not "tighten" this back to a process count
  // (run #178: ActiveProcesses == 2 on real Windows). The
  // snapshot is taken after the spawn call completed and
  // polled, because conhost creation is asynchronous: one
  // snapshot can see {worker} and a later one {worker,
  // conhost.exe}, and either timing must pass.
  void* const job_handle = supervisor->job_handle_for_test();
  ASSERT_NE(job_handle, nullptr);
  const std::uint32_t worker_pid = supervisor->status().worker_pid;
  ASSERT_NE(worker_pid, 0U);
  struct job_member {
    std::uint32_t pid;
    std::wstring base_name;
  };
  const auto observe_members = [&]() {
    std::vector<job_member> members;
    std::vector<std::uint8_t> pid_buffer(
        sizeof(JOBOBJECT_BASIC_PROCESS_ID_LIST) +
        8 * sizeof(ULONG_PTR));
    DWORD returned = 0;
    if (::QueryInformationJobObject(
            job_handle,
            JobObjectBasicProcessIdList, pid_buffer.data(),
            static_cast<DWORD>(pid_buffer.size()),
            &returned) == FALSE) {
      return members;
    }
    const auto* pid_list =
        reinterpret_cast<const JOBOBJECT_BASIC_PROCESS_ID_LIST*>(
            pid_buffer.data());
    for (DWORD i = 0; i < pid_list->NumberOfProcessIdsInList;
         ++i) {
      const auto pid =
          static_cast<std::uint32_t>(pid_list->ProcessIdList[i]);
      std::wstring base = L"<unresolved>";
      HANDLE process = ::OpenProcess(
          PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
      if (process != nullptr) {
        wchar_t image[MAX_PATH]{};
        DWORD image_size = MAX_PATH;
        if (::QueryFullProcessImageNameW(process, 0, image,
                                         &image_size) != FALSE) {
          const std::wstring image_path(image, image_size);
          const std::size_t slash =
              image_path.find_last_of(L"\\/");
          base = slash == std::wstring::npos
                     ? image_path
                     : image_path.substr(slash + 1);
        }
        ::CloseHandle(process);
      }
      members.push_back({pid, std::move(base)});
    }
    return members;
  };
  const auto members_acceptable =
      [&](const std::vector<job_member>& members) {
        bool worker_present = false;
        for (const job_member& member : members) {
          if (member.pid == worker_pid) {
            worker_present = true;
          } else if (member.base_name != L"conhost.exe") {
            return false;
          }
        }
        return worker_present;
      };
  std::vector<job_member> observed = observe_members();
  const auto members_deadline =
      std::chrono::steady_clock::now() + 2000ms;
  while (!members_acceptable(observed) &&
         std::chrono::steady_clock::now() < members_deadline) {
    std::this_thread::sleep_for(50ms);
    observed = observe_members();
  }
  std::string observed_text;
  for (const job_member& member : observed) {
    if (!observed_text.empty()) {
      observed_text += ", ";
    }
    const qcore::result<std::string> base_utf8 =
        qcore::host::detail::wide_to_utf8(member.base_name);
    observed_text += std::to_string(member.pid) + " " +
                     (base_utf8.has_value() ? base_utf8.value()
                                            : std::string{"<unconvertible>"});
  }
  EXPECT_TRUE(members_acceptable(observed))
      << "worker job members must be {worker} or {worker, "
         "conhost.exe}; observed: "
      << observed_text;

  EXPECT_TRUE(supervisor->stop().has_value());
}

// D-26: catches a worker failure after startup that stays invisible
// (log + bridge event only) or a notification that refires on
// repeated polls while the state stays failed. Drives
// poll_worker_status_for_test() directly on the UI thread with no
// wall-clock sleep against the 5 s timer.
TEST(WorkerSupervisor, D26_WorkerFailureAfterStartupNotifiesOnce) {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() /
      ("qassimz-ws-notify-once-" +
       std::to_string(
           static_cast<unsigned long>(::GetCurrentProcessId())));
  std::error_code ignored;
  std::filesystem::remove_all(root, ignored);
  std::filesystem::create_directories(root);

  std::atomic<int> notifications{0};
  std::atomic<int> degradations{0};
  std::atomic<qcore::host::host*> published{nullptr};
  std::atomic<int> exit_code{-1};

  scoped_webview_profile profile;
  qcore::host::host_options options;
  options.app_id = "QASSIMZ.Test";
  options.webview.user_data_folder = profile.path();
  options.storage_root = root;
  options.enable_worker = true;
  options.worker_exe_path = root / "no-such-worker.exe";
  // Signature gates off: with them on, the missing thumbprint
  // fails the worker terminally at create()'s first outcome,
  // which the startup box (not this callback) reports. This
  // test needs the failure to arrive after startup, through
  // the restart budget.
  options.require_signed_worker = false;
  options.on_worker_failed =
      [&notifications](const qcore::host::host_worker_status& status) {
        EXPECT_EQ(status.state, "failed");
        EXPECT_FALSE(status.last_error.empty());
        EXPECT_FALSE(status.failure_reason.empty());
        notifications.fetch_add(1);
      };
  // The degradation delivery (message-loop, never the timer
  // poll) carries the same episode with a human-readable
  // reason; the app shows its box from this handler.
  options.on_degraded = [&degradations](const std::string& reason) {
    EXPECT_NE(reason.find("worker failed"), std::string::npos)
        << reason;
    degradations.fetch_add(1);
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
      std::chrono::steady_clock::now() + kHostReadyBudget;
  while (std::chrono::steady_clock::now() < running_deadline) {
    if (app_host->current_state() ==
        qcore::host::lifecycle_state::running) {
      reached_running = true;
      break;
    }
    std::this_thread::sleep_for(10ms);
  }
  EXPECT_TRUE(reached_running)
      << "host did not reach running within "
      << std::chrono::duration_cast<std::chrono::seconds>(kHostReadyBudget)
             .count()
      << " s";

  // Wait for the worker to exhaust its restart budget and reach
  // `failed`, then drive poll_worker_status() directly on the UI
  // thread instead of sleeping against the 5 s timer.
  bool worker_failed = false;
  const auto fail_deadline =
      std::chrono::steady_clock::now() + 30000ms;
  while (std::chrono::steady_clock::now() < fail_deadline) {
    if (app_host->worker_status().state == "failed") {
      worker_failed = true;
      break;
    }
    std::this_thread::sleep_for(20ms);
  }
  EXPECT_TRUE(worker_failed)
      << "worker did not reach failed within 30 s";

  const auto drive_poll_and_drain = [app_host]() {
    auto polled = std::make_shared<std::promise<void>>();
    auto polled_future = polled->get_future();
    app_host->run_on_ui_for_test([app_host, polled] {
      app_host->poll_worker_status_for_test();
      polled->set_value();
    });
    if (polled_future.wait_for(10000ms) != std::future_status::ready) {
      return false;
    }
    // Second UI round-trip barrier: posted AFTER any
    // kDegradationAppMessage queued by the poll, so FIFO dispatch
    // guarantees delivery has completed before this returns.
    auto drained = std::make_shared<std::promise<void>>();
    auto drained_future = drained->get_future();
    app_host->run_on_ui_for_test([drained] { drained->set_value(); });
    return drained_future.wait_for(10000ms) == std::future_status::ready;
  };

  EXPECT_TRUE(drive_poll_and_drain())
      << "initial direct worker poll did not complete";
  EXPECT_EQ(notifications.load(), 1)
      << "on_worker_failed never fired for a post-startup failure";
  EXPECT_EQ(degradations.load(), 1)
      << "on_degraded must fire once for the post-startup failure";

  // Drive three additional polls directly while the state remains
  // failed: the latch must not refire.
  for (int round = 0; round < 3; ++round) {
    EXPECT_TRUE(drive_poll_and_drain())
        << "direct worker poll round " << round << " did not complete";
  }
  EXPECT_EQ(notifications.load(), 1)
      << "on_worker_failed refired while the state stayed failed";
  EXPECT_EQ(degradations.load(), 1)
      << "on_degraded must fire exactly once per episode";
  EXPECT_EQ(app_host->worker_status().state, "failed");

  const auto shutdown = app_host->request_shutdown();
  EXPECT_TRUE(shutdown.has_value());
  runner.join();
  EXPECT_EQ(exit_code.load(), qcore::host::kExitClean);
  std::filesystem::remove_all(root, ignored);
}

// D-25: catches a requested worker whose supervisor cannot even be
// created staying invisible: worker_status must say enabled +
// failed with a non-empty reason, and the recorded setup error code
// must be kInvalidArgument (asserted via the test seam instead of
// matching prose fragments). Storage is off here, so no rollback
// guard exists and the signed-worker gate makes creation fail.
TEST(WorkerSupervisor, D25_WorkerCreationFailureSurfacesInStatus) {
  scoped_webview_profile profile;
  qcore::host::host_options options;
  options.app_id = "QASSIMZ.Test";
  options.webview.user_data_folder = profile.path();
  options.enable_worker = true;
  // storage_root stays empty (storage disabled) and
  // require_signed_worker stays at its secure default.

  auto created = qcore::host::host::create(options);
  ASSERT_TRUE(created.has_value()) << created.error().to_string();
  auto app_host = std::move(created).take_value();
  ASSERT_NE(app_host, nullptr);

  const qcore::host::host_worker_status status =
      app_host->worker_status();
  EXPECT_TRUE(status.enabled)
      << "a requested worker must not read as disabled";
  EXPECT_EQ(status.state, "failed");
  EXPECT_TRUE(status.degraded);
  EXPECT_FALSE(status.failure_reason.empty());
  EXPECT_EQ(app_host->worker_setup_error_code_for_test(),
            qcore::errors::kInvalidArgument);
  EXPECT_EQ(status.worker_pid, 0U);
}

// D-21: calls enqueued while stop() is closing the supervisor
// (including calls racing the pump thread's final drain) must
// reject with a shutdown error and never hang their caller.
TEST(WorkerSupervisor, D21_CallDuringShutdownCompletesWithShutdownError) {
  auto supervisor = make_supervisor({});
  ASSERT_NE(supervisor, nullptr);
  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(10000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  ASSERT_EQ(outcome.value().state, worker_state::running);

  call_probe inflight;
  const std::uint32_t delay_ms = 30000;
  const std::vector<std::uint8_t> delay_payload{
      static_cast<std::uint8_t>(delay_ms & 0xFFU),
      static_cast<std::uint8_t>((delay_ms >> 8U) & 0xFFU),
      static_cast<std::uint8_t>((delay_ms >> 16U) & 0xFFU),
      static_cast<std::uint8_t>((delay_ms >> 24U) & 0xFFU)};
  supervisor->call("demo.delay_ms", delay_payload, inflight.callback());
  const auto inflight_deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (supervisor->pending_requests_for_test() == 0 &&
         std::chrono::steady_clock::now() < inflight_deadline) {
    std::this_thread::sleep_for(5ms);
  }
  ASSERT_GE(supervisor->pending_requests_for_test(), 1U)
      << "request never reached the channel";

  constexpr std::size_t kBurstCount = 32;
  std::vector<std::unique_ptr<call_probe>> burst;
  burst.reserve(kBurstCount);
  for (std::size_t i = 0; i < kBurstCount; ++i) {
    burst.push_back(std::make_unique<call_probe>());
  }

  std::atomic<bool> stop_ok{false};
  std::thread stopper([&supervisor, &stop_ok] {
    stop_ok.store(supervisor->stop().has_value(), std::memory_order_release);
  });

  // Enqueue calls across the full stop transition (closing flag,
  // stop_sequence, final drain, and thread exit). Using a 30 s
  // delay guarantees none can answer before stop() cancels it.
  for (std::size_t i = 0; i < kBurstCount; ++i) {
    supervisor->call("demo.delay_ms", delay_payload, burst[i]->callback());
  }
  stopper.join();
  EXPECT_TRUE(stop_ok.load(std::memory_order_acquire));

  ASSERT_TRUE(inflight.wait(5000ms)) << "in-flight call never completed";
  EXPECT_EQ(inflight.calls, 1);
  const auto inflight_result = inflight.result_or_sentinel();
  ASSERT_FALSE(inflight_result.has_value());
  EXPECT_EQ(inflight_result.error().code, ipc_errors::kIpcNotConnected);

  for (std::size_t i = 0; i < kBurstCount; ++i) {
    ASSERT_TRUE(burst[i]->wait(5000ms))
        << "burst call " << i << " hung during shutdown";
    EXPECT_EQ(burst[i]->calls, 1);
    const auto result = burst[i]->result_or_sentinel();
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error().code, ipc_errors::kIpcNotConnected);
  }

  // Once closing is latched, a subsequent call completes right
  // away with a shutdown error instead of queuing.
  call_probe after_stop;
  supervisor->call("worker.ping", {'x'}, after_stop.callback());
  ASSERT_TRUE(after_stop.wait(1000ms));
  EXPECT_EQ(after_stop.calls, 1);
  const auto after_result = after_stop.result_or_sentinel();
  ASSERT_FALSE(after_result.has_value());
  EXPECT_EQ(after_result.error().code, ipc_errors::kIpcNotConnected);
  EXPECT_NE(after_result.error().message.find("shutting down"),
            std::string::npos)
      << after_result.error().message;
}

// D-23: start() and stop() invoked from a call() callback on the
// pump thread must reject with kInvalidArgument instead of
// deadlocking against lifecycle_mutex or self-joining.
TEST(WorkerSupervisor, D23_StartAndStopRejectPumpThreadCallback) {
  auto supervisor = make_supervisor({});
  ASSERT_NE(supervisor, nullptr);
  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(10000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  ASSERT_EQ(outcome.value().state, worker_state::running);

  struct callback_results {
    std::mutex mutex;
    std::condition_variable cv;
    qcore::result<void> start_result = qcore::result<void>::ok();
    qcore::result<void> stop_result = qcore::result<void>::ok();
    bool done = false;
  };
  auto recorded = std::make_shared<callback_results>();
  worker_supervisor* const raw = supervisor.get();

  supervisor->call(
      "worker.ping", {'p'},
      [raw, recorded](const qcore::result<std::vector<std::uint8_t>>& reply) {
        EXPECT_TRUE(reply.has_value());
        const qcore::result<void> start_res = raw->start();
        const qcore::result<void> stop_res = raw->stop();
        {
          std::lock_guard<std::mutex> lock(recorded->mutex);
          recorded->start_result = start_res;
          recorded->stop_result = stop_res;
          recorded->done = true;
        }
        recorded->cv.notify_all();
      });

  {
    std::unique_lock<std::mutex> lock(recorded->mutex);
    ASSERT_TRUE(recorded->cv.wait_for(
        lock, 5000ms, [&recorded] { return recorded->done; }))
        << "callback did not complete (possible pump-thread deadlock)";
  }
  ASSERT_FALSE(recorded->start_result.has_value());
  EXPECT_EQ(recorded->start_result.error().code,
            qcore::errors::kInvalidArgument);
  ASSERT_FALSE(recorded->stop_result.has_value());
  EXPECT_EQ(recorded->stop_result.error().code,
            qcore::errors::kInvalidArgument);

  // stop() from the callback requested shutdown; calling stop()
  // from the test thread joins cleanly.
  EXPECT_TRUE(supervisor->stop().has_value());
  EXPECT_EQ(supervisor->status().state, worker_state::stopped);
}

// D-23: destroying worker_supervisor from inside a call() callback
// on the pump thread must route deletion through a deferred cleanup
// thread that joins the pump thread cleanly instead of detaching
// into a freeing impl.
TEST(WorkerSupervisor, D23_SelfDestroyFromCallbackDefersCleanly) {
  auto supervisor = make_supervisor({});
  ASSERT_NE(supervisor, nullptr);
  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(10000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  ASSERT_EQ(outcome.value().state, worker_state::running);
  HANDLE worker_process = open_process_handle(outcome.value().worker_pid);
  ASSERT_NE(worker_process, nullptr);

  auto holder = std::make_shared<std::unique_ptr<worker_supervisor>>(
      std::move(supervisor));
  auto done = std::make_shared<std::promise<void>>();
  auto done_future = done->get_future();

  (*holder)->call(
      "worker.ping", {'z'},
      [holder, done](const qcore::result<std::vector<std::uint8_t>>& reply) {
        EXPECT_TRUE(reply.has_value());
        holder->reset();
        done->set_value();
      });

  ASSERT_EQ(done_future.wait_for(5000ms), std::future_status::ready)
      << "self-destroy callback did not finish";
  EXPECT_EQ(*holder, nullptr);
  EXPECT_TRUE(worker_supervisor::wait_deferred_deletions_for_test(10000ms))
      << "deferred cleanup thread did not finish joining the pump thread";
  // F-06: the deferred-deletion notify path counted no failures.
  EXPECT_EQ(worker_supervisor::deferred_notify_error_count_for_test(), 0U);
  EXPECT_EQ(::WaitForSingleObject(worker_process, 5000),
            static_cast<DWORD>(WAIT_OBJECT_0))
      << "worker process survived self-destruction";
  ::CloseHandle(worker_process);
}

// D-24: worker_status must not publish a raw job HANDLE in the
// public status type; the handle is available only through the
// QASSIMZ_TESTING job_handle_for_test() seam while started.
TEST(WorkerSupervisor, D24_JobHandleExposedOnlyViaTestSeam) {
  constexpr bool has_public_job_handle =
      []<typename T>(T*) {
        return requires(const T& status) { status.job_handle; };
      }(static_cast<const qcore::host::worker_status*>(nullptr));
  static_assert(!has_public_job_handle,
                "worker_status must not publish a raw job_handle");

  auto supervisor = make_supervisor({});
  ASSERT_NE(supervisor, nullptr);
  EXPECT_EQ(supervisor->job_handle_for_test(), nullptr);

  ASSERT_TRUE(supervisor->start().has_value());
  const auto outcome = supervisor->wait_first_outcome(10000ms);
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
  ASSERT_EQ(outcome.value().state, worker_state::running);
  EXPECT_NE(supervisor->job_handle_for_test(), nullptr);

  EXPECT_TRUE(supervisor->stop().has_value());
  EXPECT_EQ(supervisor->job_handle_for_test(), nullptr);
}

// D-27: an unrequested worker (enable_worker=false) reports state
// "disabled" rather than "stopped", distinguishing "never requested"
// from a requested worker whose supervisor stopped cleanly.
TEST(WorkerSupervisor, D27_UnrequestedWorkerReportsDisabledState) {
  scoped_webview_profile profile;
  qcore::host::host_options options;
  options.app_id = "QASSIMZ.Test";
  options.webview.user_data_folder = profile.path();
  options.enable_worker = false;

  auto created = qcore::host::host::create(options);
  ASSERT_TRUE(created.has_value()) << created.error().to_string();
  auto app_host = std::move(created).take_value();
  ASSERT_NE(app_host, nullptr);

  const qcore::host::host_worker_status status = app_host->worker_status();
  EXPECT_FALSE(status.enabled);
  EXPECT_EQ(status.state, "disabled");
  EXPECT_FALSE(status.degraded);
  EXPECT_TRUE(status.failure_reason.empty());
  EXPECT_TRUE(status.last_error.empty());
  EXPECT_EQ(status.worker_pid, 0U);
}

// ORDER 57 (section 6.3): call_worker_sync returns kIpcNotConnected when
// the host was created with enable_worker = false.
TEST(WorkerSupervisor, CallWorkerSyncDisabledReturnsNotConnected) {
  scoped_webview_profile profile;
  qcore::host::host_options options;
  options.app_id = "QASSIMZ.Test";
  options.webview.user_data_folder = profile.path();
  options.enable_worker = false;

  auto created = qcore::host::host::create(options);
  ASSERT_TRUE(created.has_value()) << created.error().to_string();
  auto app_host = std::move(created).take_value();
  ASSERT_NE(app_host, nullptr);
  if (app_host == nullptr) {
    return;
  }

  const auto reply = app_host->call_worker_sync(
      "worker.ping", std::vector<std::uint8_t>{'h', 'i'}, 1000ms);
  ASSERT_FALSE(reply.has_value());
  EXPECT_EQ(reply.error().code, qcore::ipc::errors::kIpcNotConnected);
}

// ORDER 57 (section 6.3): call_worker_sync completes a worker.ping round
// trip against the test worker when the host has an active supervisor.
TEST(WorkerSupervisor, CallWorkerSyncPingRoundTrip) {
  scoped_webview_profile profile;
  qcore::host::host_options options;
  options.app_id = "QASSIMZ.Test";
  options.webview.user_data_folder = profile.path();
  options.enable_worker = true;
  options.worker_exe_path = worker_exe_path();
  options.require_signed_worker = false;

  auto created = qcore::host::host::create(options);
  ASSERT_TRUE(created.has_value()) << created.error().to_string();
  auto app_host = std::move(created).take_value();
  ASSERT_NE(app_host, nullptr);
  if (app_host == nullptr) {
    return;
  }

  const std::vector<std::uint8_t> ping_payload{'h', 'i'};
  const auto reply =
      app_host->call_worker_sync("worker.ping", ping_payload, 5000ms);
  ASSERT_TRUE(reply.has_value()) << reply.error().to_string();
  EXPECT_EQ(reply.value(), ping_payload);
}

// D-28: deliver_degradations() must deliver the worker snapshot
// captured at queue time rather than re-reading live state at
// delivery time. Hold delivery via the D-09 re-entry guard while
// the worker fails, queues the degradation, and recovers to running
// before delivery runs.
TEST(WorkerSupervisor, D28_DegradationCarriesQueueTimeSnapshotAcrossRecovery) {
  const std::filesystem::path root =
      std::filesystem::temp_directory_path() /
      ("qassimz-ws-d28-" +
       std::to_string(static_cast<unsigned long>(::GetCurrentProcessId())));
  std::error_code ignored;
  std::filesystem::remove_all(root, ignored);
  std::filesystem::create_directories(root);
  const std::filesystem::path exe_copy = root / "qassimz-ipc-worker-test.exe";
  std::filesystem::copy_file(worker_exe_path(), exe_copy, ignored);
  ASSERT_FALSE(ignored) << "could not copy worker exe for D-28 test";

  struct shared_state {
    std::mutex mutex;
    std::filesystem::path root;
    std::filesystem::path exe_copy;
    std::string delivered_state;
    std::string delivered_failure_reason;
    std::string delivered_last_error;
    std::string live_state_at_delivery;
    std::string hold_failure;
    std::atomic<qcore::host::host*> published{nullptr};
    std::atomic<int> exit_code{-1};
    std::atomic<int> worker_degradations{0};
    std::atomic<bool> create_failed{false};
    std::atomic<bool> finished{false};
    std::atomic<bool> recovered_before_delivery{false};
    std::atomic<bool> worker_failed_delivered{false};
  };
  auto shared = std::make_shared<shared_state>();
  shared->root = root;
  shared->exe_copy = exe_copy;

  std::thread runner([shared] {
    auto cell = std::make_shared<qcore::host::host*>(nullptr);
    qcore::host::host_options options;
    options.app_id = "QASSIMZ.Test";
    options.webview.user_data_folder = shared->root / "wv2";
    options.storage_root = shared->root / "store";
    options.enable_worker = true;
    options.worker_exe_path = shared->exe_copy;
    options.require_signed_worker = false;
    options.on_degraded = [cell, shared](const std::string& reason) {
      qcore::host::host* const host_ptr = *cell;
      if (host_ptr == nullptr) {
        return;
      }
      if (reason == "d28-hold") {
        worker_supervisor* const ws = host_ptr->worker_for_test();
        if (ws == nullptr) {
          std::lock_guard<std::mutex> lock(shared->mutex);
          shared->hold_failure = "worker_for_test returned null";
          return;
        }
        if (!ws->stop().has_value()) {
          std::lock_guard<std::mutex> lock(shared->mutex);
          shared->hold_failure = "worker stop failed";
          return;
        }
        // Remove the copied worker exe (bounded retry for transient
        // handle release) so the next cycle exhausts restarts -> failed.
        bool removed = false;
        const auto remove_deadline =
            std::chrono::steady_clock::now() + 2000ms;
        while (std::chrono::steady_clock::now() < remove_deadline) {
          std::error_code ec;
          std::filesystem::remove(shared->exe_copy, ec);
          if (!std::filesystem::exists(shared->exe_copy, ec)) {
            removed = true;
            break;
          }
          std::this_thread::sleep_for(20ms);
        }
        if (!removed) {
          std::lock_guard<std::mutex> lock(shared->mutex);
          shared->hold_failure = "could not remove worker exe copy";
          return;
        }
        if (!ws->start().has_value()) {
          std::lock_guard<std::mutex> lock(shared->mutex);
          shared->hold_failure = "worker restart into failure failed";
          return;
        }
        const auto failed_outcome = ws->wait_first_outcome(25000ms);
        if (!failed_outcome.has_value() ||
            failed_outcome.value().state != worker_state::failed) {
          std::lock_guard<std::mutex> lock(shared->mutex);
          shared->hold_failure = "worker did not reach failed state";
          return;
        }
        // Queue the worker-failure degradation while delivering_degradations_
        // is true, so delivery is deferred until after this callback returns.
        host_ptr->poll_worker_status_for_test();

        // Join the finished pump thread before restarting so start()
        // cannot race pump_main() setting thread_done = true.
        if (!ws->stop().has_value()) {
          std::lock_guard<std::mutex> lock(shared->mutex);
          shared->hold_failure = "worker stop before recovery failed";
          return;
        }
        // Recover the worker BEFORE the queued degradation is delivered.
        std::error_code copy_ec;
        std::filesystem::copy_file(worker_exe_path(), shared->exe_copy,
                                   copy_ec);
        if (copy_ec || !ws->start().has_value()) {
          std::lock_guard<std::mutex> lock(shared->mutex);
          shared->hold_failure = "could not restore and restart worker";
          return;
        }
        const auto recovered = ws->wait_first_outcome(15000ms);
        if (!recovered.has_value() ||
            recovered.value().state != worker_state::running) {
          std::lock_guard<std::mutex> lock(shared->mutex);
          shared->hold_failure = "worker did not recover to running";
          return;
        }
        shared->recovered_before_delivery.store(
            host_ptr->worker_status().state == "running",
            std::memory_order_release);
        return;
      }
      if (reason.find("worker failed") != std::string::npos) {
        shared->worker_degradations.fetch_add(1, std::memory_order_relaxed);
      }
    };
    options.on_worker_failed =
        [cell, shared](const qcore::host::host_worker_status& status) {
          qcore::host::host* const host_ptr = *cell;
          {
            std::lock_guard<std::mutex> lock(shared->mutex);
            shared->delivered_state = status.state;
            shared->delivered_failure_reason = status.failure_reason;
            shared->delivered_last_error = status.last_error;
            if (host_ptr != nullptr) {
              shared->live_state_at_delivery = host_ptr->worker_status().state;
            }
          }
          shared->worker_failed_delivered.store(true,
                                                std::memory_order_release);
        };

    auto created = qcore::host::host::create(options);
    if (!created.has_value()) {
      shared->create_failed.store(true, std::memory_order_release);
      shared->finished.store(true, std::memory_order_release);
      return;
    }
    auto app_host = std::move(created).take_value();
    *cell = app_host.get();
    shared->published.store(app_host.get(), std::memory_order_release);
    shared->exit_code.store(app_host->run(), std::memory_order_release);
    shared->finished.store(true, std::memory_order_release);
  });

  std::string failure;
  const auto wait_until = [](const auto& predicate, int seconds) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!predicate() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(10ms);
    }
    return predicate();
  };
  qcore::host::host* app_host = nullptr;
  if (!wait_until(
          [&] {
            app_host = shared->published.load(std::memory_order_acquire);
            return app_host != nullptr ||
                   shared->create_failed.load(std::memory_order_acquire);
          },
          kStartupPublishSeconds) ||
      app_host == nullptr) {
    failure = "host::create did not succeed";
  } else if (!wait_until(
                 [&] {
                   return app_host->current_state() ==
                          qcore::host::lifecycle_state::running;
                 },
                 kStartupRunningSeconds)) {
    const auto progress = app_host->startup_progress_for_test();
    failure = "host never reached running within the startup wait (phase: startup); last startup hop: ";
    failure += qcore::host::startup_hop_name(progress.last_hop);
    failure += " after ";
    failure += std::to_string(progress.elapsed_ms);
    failure += "ms";
  } else {
    app_host->run_on_ui_for_test(
        [app_host] { app_host->note_degradation_for_test("d28-hold"); });
    if (!wait_until(
            [&] {
              if (shared->worker_failed_delivered.load(
                      std::memory_order_acquire)) {
                return true;
              }
              std::lock_guard<std::mutex> lock(shared->mutex);
              return !shared->hold_failure.empty();
            },
            kStartupPublishSeconds)) {
      failure = "worker-failure degradation was never delivered";
    }
    static_cast<void>(app_host->request_shutdown());
    if (!wait_until(
            [&] {
              return shared->exit_code.load(std::memory_order_acquire) != -1;
            },
            30)) {
      if (failure.empty()) {
        failure = "run() did not return after shutdown";
      }
    }
  }
  if (shared->finished.load(std::memory_order_acquire)) {
    runner.join();
  } else {
    if (failure.empty()) {
      failure = "runner thread did not finish";
    }
    runner.detach();
  }
  std::filesystem::remove_all(root, ignored);

  ASSERT_TRUE(failure.empty()) << failure;
  {
    std::lock_guard<std::mutex> lock(shared->mutex);
    ASSERT_TRUE(shared->hold_failure.empty()) << shared->hold_failure;
    EXPECT_TRUE(
        shared->recovered_before_delivery.load(std::memory_order_acquire));
    EXPECT_EQ(shared->live_state_at_delivery, "running")
        << "worker must already be running when delivery runs";
    EXPECT_EQ(shared->delivered_state, "failed")
        << "delivery must carry the queue-time failed snapshot";
    EXPECT_FALSE(shared->delivered_failure_reason.empty());
    EXPECT_FALSE(shared->delivered_last_error.empty());
  }
  EXPECT_EQ(shared->worker_degradations.load(std::memory_order_relaxed), 1);
  EXPECT_EQ(shared->exit_code.load(std::memory_order_acquire),
            qcore::host::kExitClean);
}

// D-44: connect timeouts, launch failures, and handshake timeouts
// must be distinguished from a real worker exit, and a connect
// timeout message must explicitly name the timeout.
TEST(WorkerSupervisor, D44_ConnectTimeoutReportsTimeoutNotExit) {
  // 1. Connect timeout: point the child worker at a nonexistent pipe
  // while the supervisor waits on its own pipe with a short timeout
  // (500 ms < worker's 5 s client connect budget).
  {
    worker_supervisor_options options;
    options.worker_exe = worker_exe_path();
    options.require_signed_worker = false;
    options.handshake_timeout = 500ms;
    options.max_restarts = 0;
    auto made = worker_supervisor::create(std::move(options));
    ASSERT_TRUE(made.has_value()) << made.error().to_string();
    auto supervisor = std::move(made).take_value();
    supervisor->set_worker_pipe_arg_override_for_test(
        "\\\\.\\pipe\\qassimz-d44-nonexistent-" +
        std::to_string(
            static_cast<unsigned long>(::GetCurrentProcessId())));

    ASSERT_TRUE(supervisor->start().has_value());
    const auto outcome = supervisor->wait_first_outcome(10000ms);
    ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
    EXPECT_EQ(outcome.value().state, worker_state::failed);
    ASSERT_TRUE(outcome.value().last_error.has_value());
    const qcore::error err =
        outcome.value().last_error.value_or(qcore::error{});
    EXPECT_EQ(err.code, ipc_errors::kIpcTimeout);
    EXPECT_NE(err.message.find("timeout"), std::string::npos) << err.message;
    EXPECT_EQ(err.message.find("exited"), std::string::npos) << err.message;
    EXPECT_TRUE(supervisor->stop().has_value());
  }

  // 2. Real exit during connect: must report the phase and exit code.
  {
    worker_supervisor_options options;
    options.worker_exe = worker_exe_path();
    options.require_signed_worker = false;
    options.max_restarts = 0;
    options.extra_env = {{"QASSIMZ_WORKER_TEST_MODE", "exit-immediately"}};
    auto made = worker_supervisor::create(std::move(options));
    ASSERT_TRUE(made.has_value()) << made.error().to_string();
    auto supervisor = std::move(made).take_value();

    ASSERT_TRUE(supervisor->start().has_value());
    const auto outcome = supervisor->wait_first_outcome(10000ms);
    ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
    EXPECT_EQ(outcome.value().state, worker_state::failed);
    ASSERT_TRUE(outcome.value().last_error.has_value());
    const qcore::error err =
        outcome.value().last_error.value_or(qcore::error{});
    EXPECT_EQ(err.code, ipc_errors::kIpcNotConnected);
    EXPECT_NE(err.message.find("exited during connect"), std::string::npos)
        << err.message;
    EXPECT_NE(err.message.find("exit code 3"), std::string::npos)
        << err.message;
    EXPECT_TRUE(supervisor->stop().has_value());
  }

  // 3. Launch failure: must report launch failure, not an exit.
  {
    worker_supervisor_options options;
    options.worker_exe = std::filesystem::temp_directory_path() /
                         "qassimz-d44-no-such-worker.exe";
    options.require_signed_worker = false;
    options.max_restarts = 0;
    auto made = worker_supervisor::create(std::move(options));
    ASSERT_TRUE(made.has_value()) << made.error().to_string();
    auto supervisor = std::move(made).take_value();

    ASSERT_TRUE(supervisor->start().has_value());
    const auto outcome = supervisor->wait_first_outcome(10000ms);
    ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
    EXPECT_EQ(outcome.value().state, worker_state::failed);
    ASSERT_TRUE(outcome.value().last_error.has_value());
    const qcore::error err =
        outcome.value().last_error.value_or(qcore::error{});
    EXPECT_NE(err.message.find("launch failed"), std::string::npos)
        << err.message;
    EXPECT_EQ(err.message.find("exited"), std::string::npos) << err.message;
    EXPECT_TRUE(supervisor->stop().has_value());
  }
}

#endif  // _WIN32

// D-10: stop() during a slow injected verifier returns at the
// named deadline with kIpcTimeout instead of blocking until
// verification finishes; once the verifier is released the
// detached pump thread exits at its stop check and the
// supervisor destructs cleanly.
TEST(WorkerSupervisor, StopDuringSlowVerifierHitsDeadline) {
  qcore::security::in_memory_rollback_guard guard;
  auto release_verifier = std::make_shared<std::promise<void>>();
  auto verifier_entered = std::make_shared<std::promise<void>>();
  worker_supervisor_options options;
  options.worker_exe = worker_exe_path();
  options.worker_signer_thumbprint = dummy_thumbprint();
  options.rollback_guard = &guard;
  options.authenticode_verifier =
      [release_verifier, verifier_entered](const std::filesystem::path&) {
        verifier_entered->set_value();
        release_verifier->get_future().wait();
        return qcore::result<void>::ok();
      };
  auto made = worker_supervisor::create(std::move(options));
  ASSERT_TRUE(made.has_value()) << made.error().to_string();
  auto supervisor = std::move(made).take_value();

  ASSERT_TRUE(supervisor->start().has_value());
  verifier_entered->get_future().wait();

  const auto started = std::chrono::steady_clock::now();
  const auto stopped = supervisor->stop();
  const auto elapsed = std::chrono::steady_clock::now() - started;
  ASSERT_FALSE(stopped.has_value());
  EXPECT_EQ(stopped.error().code, qcore::ipc::errors::kIpcTimeout);
  EXPECT_GE(elapsed, worker_supervisor::kStopDeadline - 1000ms);
  EXPECT_LT(elapsed, worker_supervisor::kStopDeadline + 5000ms);

  release_verifier->set_value();
  supervisor.reset();
}

// F-15 (Order 49 Batch 5): after stop() hits its deadline and
// detaches the pump thread (D-10), start() must refuse while the
// detached pump is still alive — the thread object is no longer
// joinable, so the old joinable() gate let a second pump spawn
// beside its predecessor. Once the predecessor truly exits,
// start() succeeds again. On the old code the first start() below
// succeeds (second pump), failing this test.
TEST(WorkerSupervisor, F15_StartRefusedWhileDetachedPumpAlive) {
  qcore::security::in_memory_rollback_guard guard;
  auto release_verifier = std::make_shared<std::promise<void>>();
  auto verifier_entered = std::make_shared<std::promise<void>>();
  worker_supervisor_options options;
  options.worker_exe = worker_exe_path();
  options.worker_signer_thumbprint = dummy_thumbprint();
  options.rollback_guard = &guard;
  options.authenticode_verifier =
      [release_verifier, verifier_entered](const std::filesystem::path&) {
        verifier_entered->set_value();
        release_verifier->get_future().wait();
        return qcore::result<void>::ok();
      };
  auto made = worker_supervisor::create(std::move(options));
  ASSERT_TRUE(made.has_value()) << made.error().to_string();
  auto supervisor = std::move(made).take_value();

  ASSERT_TRUE(supervisor->start().has_value());
  verifier_entered->get_future().wait();

  const auto stopped = supervisor->stop();
  ASSERT_FALSE(stopped.has_value());
  ASSERT_EQ(stopped.error().code, qcore::ipc::errors::kIpcTimeout);

  // The detached pump is still blocked in the verifier: start()
  // must refuse, spawning no second pump.
  const auto refused = supervisor->start();
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, qcore::errors::kInvalidArgument);

  release_verifier->set_value();
  // The predecessor exits at its stop check; start() then succeeds
  // (bounded poll — the exit is prompt once released).
  bool restarted = false;
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < deadline) {
    if (supervisor->start().has_value()) {
      restarted = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  ASSERT_TRUE(restarted) << "start() never succeeded after pump exit";
  EXPECT_TRUE(supervisor->stop().has_value());
}

// --- REG-268: the manifest's codec list against the compiled pin -----------

namespace {

std::string codec_json_entry(const std::string& name,
                             const qcore::security::sha256_digest& digest) {
  return "{\"name\":\"" + name + "\",\"sha256\":\"" + digest_hex(digest) + "\"}";
}

// A manifest body built as text so these cases do not depend on the JSON
// writer's array API. An empty codecs_json omits the key entirely.
std::vector<std::uint8_t> manifest_with_codecs(
    std::uint64_t version, std::span<const std::uint8_t> exe_bytes,
    const std::string& codecs_json) {
  const auto digest = qcore::security::sha256(exe_bytes);
  std::string text = "{\"version\":" + std::to_string(version) +
                     ",\"sha256\":\"" + digest_hex(digest.value()) + "\"";
  if (!codecs_json.empty()) {
    text += ",\"codecs\":" + codecs_json;
  }
  text += "}";
  return std::vector<std::uint8_t>(text.begin(), text.end());
}

qcore::security::sha256_digest seeded_digest(std::uint8_t seed) {
  qcore::security::sha256_digest digest{};
  digest.fill(seed);
  return digest;
}

}  // namespace

TEST(WorkerManifest, MatchingCodecListAccepted) {
  qcore::security::testing::test_keypair keys;
  ASSERT_TRUE(qcore::security::testing::generate_test_keypair(keys));
  qcore::security::in_memory_rollback_guard guard;
  const auto codec_digest = seeded_digest(0x11);
  const std::vector<qcore::security::codec_pin_entry> pin{
      {"avcodec-61.dll", codec_digest}};
  const auto manifest = manifest_with_codecs(
      1, kExeBytes, "[" + codec_json_entry("avcodec-61.dll", codec_digest) + "]");
  const auto sig = sign_manifest(keys, 1, manifest);
  const auto outcome = detail::verify_worker_manifest(
      detail::worker_manifest_inputs{manifest, sig, kExeBytes, pin},
      test_verifier(keys, guard));
  ASSERT_TRUE(outcome.has_value()) << outcome.error().to_string();
}

TEST(WorkerManifest, CodecDigestMismatchRejected) {
  qcore::security::testing::test_keypair keys;
  ASSERT_TRUE(qcore::security::testing::generate_test_keypair(keys));
  qcore::security::in_memory_rollback_guard guard;
  const std::vector<qcore::security::codec_pin_entry> pin{
      {"avcodec-61.dll", seeded_digest(0x11)}};
  const auto manifest = manifest_with_codecs(
      1, kExeBytes,
      "[" + codec_json_entry("avcodec-61.dll", seeded_digest(0x22)) + "]");
  const auto sig = sign_manifest(keys, 1, manifest);
  const auto outcome = detail::verify_worker_manifest(
      detail::worker_manifest_inputs{manifest, sig, kExeBytes, pin},
      test_verifier(keys, guard));
  ASSERT_FALSE(outcome.has_value());
  EXPECT_NE(outcome.error().message.find("avcodec-61.dll"), std::string::npos);
  EXPECT_EQ(guard.highest_seen(detail::kWorkerManifestPayloadType).value(), 0U);
}

TEST(WorkerManifest, CodecMissingFromManifestRejected) {
  qcore::security::testing::test_keypair keys;
  ASSERT_TRUE(qcore::security::testing::generate_test_keypair(keys));
  qcore::security::in_memory_rollback_guard guard;
  const std::vector<qcore::security::codec_pin_entry> pin{
      {"avcodec-61.dll", seeded_digest(0x11)},
      {"zlib1.dll", seeded_digest(0x33)}};
  const auto manifest = manifest_with_codecs(
      1, kExeBytes, "[" + codec_json_entry("avcodec-61.dll", seeded_digest(0x11)) + "]");
  const auto sig = sign_manifest(keys, 1, manifest);
  const auto outcome = detail::verify_worker_manifest(
      detail::worker_manifest_inputs{manifest, sig, kExeBytes, pin},
      test_verifier(keys, guard));
  ASSERT_FALSE(outcome.has_value());
  EXPECT_NE(outcome.error().message.find("zlib1.dll"), std::string::npos);
}

TEST(WorkerManifest, CodecNotInPinRejected) {
  qcore::security::testing::test_keypair keys;
  ASSERT_TRUE(qcore::security::testing::generate_test_keypair(keys));
  qcore::security::in_memory_rollback_guard guard;
  const std::vector<qcore::security::codec_pin_entry> pin{
      {"avcodec-61.dll", seeded_digest(0x11)}};
  const auto manifest = manifest_with_codecs(
      1, kExeBytes,
      "[" + codec_json_entry("avcodec-61.dll", seeded_digest(0x11)) + "," +
          codec_json_entry("libx264-164.dll", seeded_digest(0x44)) + "]");
  const auto sig = sign_manifest(keys, 1, manifest);
  const auto outcome = detail::verify_worker_manifest(
      detail::worker_manifest_inputs{manifest, sig, kExeBytes, pin},
      test_verifier(keys, guard));
  ASSERT_FALSE(outcome.has_value());
  EXPECT_NE(outcome.error().message.find("libx264-164.dll"), std::string::npos);
}

TEST(WorkerManifest, DuplicateCodecNameRejected) {
  qcore::security::testing::test_keypair keys;
  ASSERT_TRUE(qcore::security::testing::generate_test_keypair(keys));
  qcore::security::in_memory_rollback_guard guard;
  const std::vector<qcore::security::codec_pin_entry> pin{
      {"avcodec-61.dll", seeded_digest(0x11)}};
  const auto manifest = manifest_with_codecs(
      1, kExeBytes,
      "[" + codec_json_entry("avcodec-61.dll", seeded_digest(0x11)) + "," +
          codec_json_entry("AVCODEC-61.dll", seeded_digest(0x11)) + "]");
  const auto sig = sign_manifest(keys, 1, manifest);
  const auto outcome = detail::verify_worker_manifest(
      detail::worker_manifest_inputs{manifest, sig, kExeBytes, pin},
      test_verifier(keys, guard));
  ASSERT_FALSE(outcome.has_value());
  EXPECT_NE(outcome.error().message.find("more than once"), std::string::npos);
}

TEST(WorkerManifest, UnknownKeyStillRejected) {
  qcore::security::testing::test_keypair keys;
  ASSERT_TRUE(qcore::security::testing::generate_test_keypair(keys));
  qcore::security::in_memory_rollback_guard guard;
  const auto digest = qcore::security::sha256(kExeBytes);
  std::string text = "{\"version\":1,\"sha256\":\"" + digest_hex(digest.value()) +
                     "\",\"extra\":true}";
  const std::vector<std::uint8_t> manifest(text.begin(), text.end());
  const auto sig = sign_manifest(keys, 1, manifest);
  const auto outcome = detail::verify_worker_manifest(
      detail::worker_manifest_inputs{manifest, sig, kExeBytes, {}},
      test_verifier(keys, guard));
  ASSERT_FALSE(outcome.has_value());
  EXPECT_NE(outcome.error().message.find("codecs"), std::string::npos);
}

TEST(WorkerManifest, ManifestWithoutCodecsRejectedWhenBuildPins) {
  qcore::security::testing::test_keypair keys;
  ASSERT_TRUE(qcore::security::testing::generate_test_keypair(keys));
  qcore::security::in_memory_rollback_guard guard;
  const std::vector<qcore::security::codec_pin_entry> pin{
      {"avcodec-61.dll", seeded_digest(0x11)}};
  const auto manifest = manifest_with_codecs(1, kExeBytes, "");
  const auto sig = sign_manifest(keys, 1, manifest);
  const auto outcome = detail::verify_worker_manifest(
      detail::worker_manifest_inputs{manifest, sig, kExeBytes, pin},
      test_verifier(keys, guard));
  ASSERT_FALSE(outcome.has_value());
  EXPECT_NE(outcome.error().message.find("avcodec-61.dll"), std::string::npos);
}
