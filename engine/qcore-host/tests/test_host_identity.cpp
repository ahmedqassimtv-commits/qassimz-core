// GTest suite for the Wave 2, item 4 app-identity contract — the
// neutral defaults and the option-level rebranding surface (Phase 03
// hardening). Headless: it only inspects the option structs —
// host::create / window::create need Win32 and cannot run here, so the
// behaviors that live in create() (empty app_id fails, empty title
// falls back to "Host", an unset icon forces nothing, the user-data
// folder derives from app_id, SetCurrentProcessExplicitAppUserModelID)
// are pinned by these defaults plus the documented contract in
// host.hpp / window.hpp, and proven end-to-end in CI + on Windows.
//
// What IS covered here: no "QASSIMZ" default survives in the option
// structs; every identity input (title, icon, app_id, user-data folder,
// allowed_host) is settable through options alone. What is NOT covered
// here: host::register_handler / host::emit_event themselves — they are
// thin forwards onto the bridge registry (covered in
// test_host_bridge.cpp: duplicate rejection, validator hook) and
// make_event + webview post_message (covered in
// test_host_webview_fake.cpp: the fake round-trips the exact event
// string); the full host-level path needs a real window/webview, so it
// is Windows-only (CI + the user's PC).
#include "host_test_wait.hpp"
#include "gtest/gtest.h"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <atomic>
#include <chrono>
#include <thread>
#include <utility>
#include <vector>

#include "qcore/host/host.hpp"
#include "qcore/logging.hpp"
#include "qcore/host/security.hpp"
#include "qcore/host/storage_runtime.hpp"
#include "qcore/host/webview.hpp"
#include "qcore/host/window.hpp"
#include "teardown_close_report.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

// The helpers live in qcore::host::test, and the argument's namespace
// (qcore::host) does not bring them into an unqualified call. Name them once
// here so the call sites below read as the outcome they wait for.
using qcore::host::test::wait_for_startup_outcome;

namespace {

using qcore::host::host_options;
using qcore::host::security_policy;
using qcore::host::window_options;

// ORDER F, corrected: a wait that expects `running` outlasts the host's startup
// deadline, because a real stall is explained by the deadline, not by the test's
// own timeout. The publish wait lives in host_test_wait.hpp, sized from
// measurement and shared with the activation tests.
using qcore::host::test::kStartupPublishSeconds;
constexpr int kStartupRunningSeconds = 25;

// ---------------------------------------------------------------------------
// Window identity: neutral title default, unset icon default.
// ---------------------------------------------------------------------------

TEST(HostIdentity, WindowDefaultTitleIsNeutralHost) {
  const window_options options;
  // Was "QASSIMZ Host" before Wave 2 — qcore-host carries no app name.
  EXPECT_EQ(options.title, "Host");
  EXPECT_EQ(options.width, 1280);
  EXPECT_EQ(options.height, 800);
  EXPECT_FALSE(options.start_fullscreen);
}

TEST(HostIdentity, WindowDefaultIconResourceIdIsUnset) {
  const window_options options;
  // Unset means "no custom icon is forced" (window.hpp): the class uses
  // IDI_APPLICATION, exactly as before.
  EXPECT_FALSE(options.icon_resource_id.has_value());
}

TEST(HostIdentity, WindowTitleAndIconAreSettableThroughOptions) {
  window_options options;
  options.title = "My Application";
  options.icon_resource_id = std::uint16_t{101};
  EXPECT_EQ(options.title, "My Application");
  ASSERT_TRUE(options.icon_resource_id.has_value());
  EXPECT_EQ(options.icon_resource_id.value(), 101);
}

// ---------------------------------------------------------------------------
// Host identity: app_id is required (no silent default); the user-data
// folder and the virtual host are overridable through options.
// ---------------------------------------------------------------------------

TEST(HostIdentity, HostAppIdHasNoDefault) {
  const host_options options;
  // Deliberately empty: host::create() fails with kInvalidArgument when
  // app_id is empty (host.hpp) — there is no silent default, because a
  // wrong taskbar identity / user-data folder is worse than a loud
  // startup failure. The application sets its own id in Step 4.
  EXPECT_TRUE(options.app_id.empty());
}

TEST(HostIdentity, HostAppIdIsSettableThroughOptions) {
  host_options options;
  options.app_id = "com.example.myapp";
  EXPECT_EQ(options.app_id, "com.example.myapp");
}

TEST(HostIdentity, UserDataFolderOverrideIsSettableThroughOptions) {
  host_options options;
  // Empty by default (derive from app_id in host::create); a non-empty
  // value is used as-is and app_id is not consulted for the folder.
  EXPECT_TRUE(options.webview.user_data_folder.empty());
  options.webview.user_data_folder =
      std::filesystem::path("C:/Example/Data/WebView2");
  EXPECT_EQ(options.webview.user_data_folder,
            std::filesystem::path("C:/Example/Data/WebView2"));
}

TEST(HostIdentity, AllowedHostDefaultIsKeptButOverridable) {
  // The virtual host keeps its default (security.hpp) AND is overridable
  // — the two halves of the item-4 decision. The predicate-level proof
  // lives in test_host_security.cpp (AllowedHostIsOverridableThrough
  // Options); this pins the option default itself.
  host_options options;
  EXPECT_EQ(options.webview.security.allowed_host, "app.qassimz.local");
  EXPECT_EQ(options.webview.security.allowed_host,
            std::string(qcore::host::kDefaultAllowedHost));
  options.webview.security.allowed_host = "app.example.test";
  EXPECT_EQ(options.webview.security.allowed_host, "app.example.test");
  EXPECT_EQ(qcore::host::mapped_origin(options.webview.security),
            "https://app.example.test");
}

}  // namespace

// HOST-03: empty user-data folder fails closed at option
// validation (before any WebView2 call).
TEST(WebViewOptions, WebViewRejectsEmptyUserDataFolder) {
  qcore::host::webview_options options;
  const auto rejected = qcore::host::validate_webview_options(options);
  ASSERT_FALSE(rejected.has_value());
  EXPECT_EQ(rejected.error().code, qcore::errors::kInvalidArgument);
  options.user_data_folder = "some/profile";
  EXPECT_TRUE(qcore::host::validate_webview_options(options).has_value());
}

#if defined(_WIN32)
// HOST-09 + HOST-08 (Windows-only): a shutdown requested during
// startup terminates run() promptly with a clean exit, and the
// teardown order (webview reset before CoUninitialize) leaves COM
// usable — a second create/run cycle in the same process works.
//
// Threading contract under test: create() and run() share the UI
// (runner) thread — the window and the WebView2 STA belong to its
// message queue — while request_shutdown() arrives from the test
// thread and must be marshaled back. Every wait is bounded and
// checked: a hung shutdown fails this test in seconds with the
// lifecycle state named, never by burning the CI job's time limit
// (run #130 hung here for 6h in all four Windows jobs).
TEST(HostLifecycleWin32, ShutdownDuringStartupExitsCleanlyTwice) {
  // Per-cycle shared state on the heap: the runner thread captures a
  // shared_ptr copy, so on a timeout the test can DETACH the runner
  // instead of joining it unboundedly (run #142: the 30s exit bound
  // expired, then join() waited until the 180s ctest timeout killed
  // the binary). Every wait below is bounded; worst case per cycle
  // is 20s (publish) + 20s (startup) + 30s (exit) = 70s, two cycles
  // 140s < the 180s ctest timeout, even when everything fails.
  struct cycle_state {
    std::atomic<qcore::host::host*> published{nullptr};
    std::atomic<bool> create_failed{false};
    std::atomic<int> exit_code{-1};
    std::atomic<bool> finished{false};
    // Written by the runner before `finished` is stored; read by the
    // test only after observing `finished` (acquire), so no lock.
    std::unique_ptr<qcore::host::host> retired;
  };
  for (int cycle = 0; cycle < 2; ++cycle) {
    auto state = std::make_shared<cycle_state>();
    std::thread runner([state, cycle] {
      qcore::host::host_options options;
      options.app_id = "QASSIMZ.TestHost";
      // Per-cycle profile: sequential cycles must not contend for one
      // WebView2 user-data folder while the previous cycle's browser
      // processes wind down.
      options.webview.user_data_folder =
          std::filesystem::temp_directory_path() /
          ("qassimz-testhost-cycle-" + std::to_string(cycle));
      auto created = qcore::host::host::create(options);
      if (!created.has_value()) {
        state->create_failed.store(true, std::memory_order_release);
        state->finished.store(true, std::memory_order_release);
        return;
      }
      auto host_instance = std::move(created).take_value();
      state->published.store(host_instance.get(),
                             std::memory_order_release);
      state->exit_code.store(host_instance->run(),
                             std::memory_order_release);
      state->retired = std::move(host_instance);
      state->finished.store(true, std::memory_order_release);
    });
    // No ASSERT before the thread is joined or detached: a fatal
    // assertion would return with `runner` still joinable and
    // std::terminate the test process. Record the first failure,
    // always join-or-detach, then assert.
    std::string failure;
    const auto publish_deadline =
        std::chrono::steady_clock::now() +
        std::chrono::seconds(kStartupPublishSeconds);
    while (state->published.load(std::memory_order_acquire) == nullptr &&
           !state->create_failed.load(std::memory_order_acquire) &&
           std::chrono::steady_clock::now() < publish_deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    qcore::host::host* const host_instance =
        state->published.load(std::memory_order_acquire);
    if (state->create_failed.load(std::memory_order_acquire)) {
      failure = "host::create failed on the runner thread";
    } else if (host_instance == nullptr) {
      failure = "host was not published within the startup wait (phase: create)";
    } else {
      // Request shutdown as soon as the lifecycle leaves `created`
      // (starting or running): either path must end the loop.
      const auto startup_deadline =
          std::chrono::steady_clock::now() +
        std::chrono::seconds(kStartupRunningSeconds);
      while (host_instance->current_state() ==
                 qcore::host::lifecycle_state::created &&
             std::chrono::steady_clock::now() < startup_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      if (host_instance->current_state() ==
          qcore::host::lifecycle_state::created) {
        failure = "lifecycle never left `created` within the startup wait (phase: startup); last startup hop: " +
                  std::string(qcore::host::startup_hop_name(
                      host_instance->startup_progress_for_test().last_hop));
      } else if (!host_instance->request_shutdown().has_value()) {
        failure = "request_shutdown failed";
      } else {
        const auto exit_deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (state->exit_code.load(std::memory_order_acquire) == -1 &&
               std::chrono::steady_clock::now() < exit_deadline) {
          std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (state->exit_code.load(std::memory_order_acquire) == -1) {
          failure =
              "run() did not return within 30s of request_shutdown (phase: shutdown); state=" +
              std::string(qcore::host::lifecycle_state_name(
                  host_instance->current_state()));
        }
      }
    }
    if (state->finished.load(std::memory_order_acquire)) {
      runner.join();
    } else {
      // Bounded failure path: never join a runner whose run() may
      // never return. The shared state (and the host it will retire)
      // stays alive through the runner's shared_ptr copy; the test
      // stops touching the host pointer from here on.
      if (failure.empty()) {
        failure = "runner thread did not finish within the bounded waits";
      }
      runner.detach();
    }
    ASSERT_TRUE(failure.empty()) << failure;
    ASSERT_NE(state->retired, nullptr);
    EXPECT_EQ(state->exit_code.load(std::memory_order_acquire),
              qcore::host::kExitClean);
    const auto final_state = state->retired->current_state();
    EXPECT_TRUE(final_state == qcore::host::lifecycle_state::failed ||
                final_state == qcore::host::lifecycle_state::stopped);
  }
}

// D-01 regression net: destroy the host ON ITS OWNING THREAD
// immediately after create(), without run() and without pumping
// a message loop. Member declaration order destroys bridge_,
// recovery_, options_ and lifecycle_ before window_/webview_,
// so if ~host did not tear the UI down explicitly (worker ->
// webview -> window), a WebView2 startup completion or a queued
// poll callback could touch destroyed members during implicit
// member destruction. This is a lifetime test, not an assertion
// on member addresses: its failure mode is a crash or a hang,
// which the windows-msvc-asan job reports; a plain debug build
// will usually pass even when the order is wrong.
TEST(HostLifecycleWin32, DestroyDuringStartupOnOwningThread) {
  struct destroy_state {
    std::atomic<bool> create_failed{false};
    std::atomic<bool> finished{false};
  };
  auto state = std::make_shared<destroy_state>();
  std::thread runner([state] {
    qcore::host::host_options options;
    options.app_id = "QASSIMZ.TestHost";
    options.webview.user_data_folder =
        std::filesystem::temp_directory_path() /
        "qassimz-testhost-destroy-during-startup";
    auto created = qcore::host::host::create(options);
    if (!created.has_value()) {
      state->create_failed.store(true, std::memory_order_release);
      state->finished.store(true, std::memory_order_release);
      return;
    }
    auto host_instance = std::move(created).take_value();
    // Destroy on this owning thread right away: no run(), no
    // message pump. ~host must close the webview against the
    // live window and reset both UI objects before the members
    // their callbacks read are destroyed.
    host_instance.reset();
    state->finished.store(true, std::memory_order_release);
  });
  // No ASSERT before the thread is joined or detached (same rule
  // as the test above): record the failure, always join-or-detach,
  // then assert. Bounded 30 s wait for the finished flag.
  std::string failure;
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (!state->finished.load(std::memory_order_acquire) &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  if (state->create_failed.load(std::memory_order_acquire)) {
    failure = "host::create failed on the runner thread";
  } else if (!state->finished.load(std::memory_order_acquire)) {
    failure = "destroy did not complete within 30s (phase: teardown)";
  }
  if (state->finished.load(std::memory_order_acquire)) {
    runner.join();
  } else {
    runner.detach();
  }
  ASSERT_TRUE(failure.empty()) << failure;
}

// REG-204: the step records of the post-loop tail and of the destructor body,
// asserted rather than argued from the source. Every record the host writes
// goes through qcore::logging::logger::instance(), which keeps its recent
// records in a ring buffer, and recent_breadcrumbs() is the only capture path
// the logger exposes (there is no sink-registration API). This is the same
// path test_host_activation.cpp already reads records through.
//
// The assertion is the exact interleaved sequence: each of the four post-loop
// steps and each of the three destructor steps reports "teardown step started"
// and then "teardown step completed", in that order. A step that never returns
// logs only its start, so the completed half also proves none of them was
// killed. Order is the whole point: the records have to show the tail running
// before the destructor body, and the destructor body running webview close
// before the window release.
TEST(HostLifecycleWin32, TeardownStepRecordsNameEveryCoveredStep) {
  struct state {
    std::atomic<qcore::host::host*> published{nullptr};
    std::atomic<bool> create_failed{false};
    std::atomic<bool> finished{false};
    std::atomic<int> exit_code{-1};
  };
  auto state_ptr = std::make_shared<state>();
  std::thread runner([state_ptr] {
    qcore::host::host_options options;
    options.app_id = "QASSIMZ.TestHost";
    // Own profile, like the lifecycle tests above: this test must not contend
    // for a WebView2 user-data folder another cycle is still winding down.
    options.webview.user_data_folder =
        std::filesystem::temp_directory_path() /
        "qassimz-testhost-teardown-records";
    auto created = qcore::host::host::create(options);
    if (!created.has_value()) {
      state_ptr->create_failed.store(true, std::memory_order_release);
      state_ptr->finished.store(true, std::memory_order_release);
      return;
    }
    auto host_instance = std::move(created).take_value();
    state_ptr->published.store(host_instance.get(),
                               std::memory_order_release);
    state_ptr->exit_code.store(host_instance->run(),
                               std::memory_order_release);
    // The destructor steps run here, on the thread that owned the message
    // loop, which is the order apps/qassimz-host/src/main.cpp uses.
    host_instance.reset();
    state_ptr->finished.store(true, std::memory_order_release);
  });

  // No ASSERT before the thread is joined or detached (same rule as the tests
  // above): record the first failure, always join-or-detach, then assert.
  std::string failure;
  const auto publish_deadline =
      std::chrono::steady_clock::now() +
      std::chrono::seconds(kStartupPublishSeconds);
  while (state_ptr->published.load(std::memory_order_acquire) == nullptr &&
         !state_ptr->create_failed.load(std::memory_order_acquire) &&
         std::chrono::steady_clock::now() < publish_deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  qcore::host::host* const host_instance =
      state_ptr->published.load(std::memory_order_acquire);
  if (state_ptr->create_failed.load(std::memory_order_acquire)) {
    failure = "host::create failed on the runner thread";
  } else if (host_instance == nullptr) {
    failure = "host was not published within the startup wait (phase: create)";
  } else if (!host_instance->request_shutdown().has_value()) {
    // Requested as soon as the host is published, while it is still in
    // `created`: create() has already recorded the UI thread as the owner, so
    // the request marshals instead of running inline here, and run()'s
    // loop-entry latch turns it into the startup-abort path, which is the path
    // where the webview was never closed. That is the case REG-203 exists for.
    failure = "request_shutdown failed";
  } else {
    const auto exit_deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (state_ptr->exit_code.load(std::memory_order_acquire) == -1 &&
           std::chrono::steady_clock::now() < exit_deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (state_ptr->exit_code.load(std::memory_order_acquire) == -1) {
      failure = "run() did not return within 30s of request_shutdown (phase: shutdown)";
    } else {
      const auto destroy_deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(15);
      while (!state_ptr->finished.load(std::memory_order_acquire) &&
             std::chrono::steady_clock::now() < destroy_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      if (!state_ptr->finished.load(std::memory_order_acquire)) {
        failure = "the destructor did not finish within 15s of run() returning";
      }
    }
  }
  if (state_ptr->finished.load(std::memory_order_acquire)) {
    runner.join();
  } else {
    runner.detach();
  }
  ASSERT_TRUE(failure.empty()) << failure;
  ASSERT_NE(state_ptr->exit_code.load(std::memory_order_acquire), -1)
      << "run() never returned";

  std::vector<std::string> observed;
  std::vector<std::string> observed_steps;
  for (const auto& record :
       qcore::logging::logger::instance().recent_breadcrumbs(256)) {
    if (record.message != "teardown step started" &&
        record.message != "teardown step completed") {
      continue;
    }
    std::string step;
    for (const auto& field : record.fields) {
      if (field.key == "step") {
        step = field.value;
      }
    }
    observed.push_back(record.message + " " + step);
    observed_steps.push_back(step);
  }
  const std::vector<std::string> expected = {
      "teardown step started worker_stop_after_loop",
      "teardown step completed worker_stop_after_loop",
      "teardown step started webview_reset_after_loop",
      "teardown step completed webview_reset_after_loop",
      "teardown step started storage_shutdown_after_loop",
      "teardown step completed storage_shutdown_after_loop",
      "teardown step started com_uninitialize_after_loop",
      "teardown step completed com_uninitialize_after_loop",
      "teardown step started worker_stop_destructor",
      "teardown step completed worker_stop_destructor",
      "teardown step started webview_close_destructor",
      "teardown step completed webview_close_destructor",
      "teardown step started window_release_destructor",
      "teardown step completed window_release_destructor",
  };
  // Exactly fourteen, not at least fourteen. The ordered shutdown path writes
  // its own teardown step records (save_state, kill_timer, worker_stop,
  // webview_close, window_reset), so a larger count means this run went
  // through perform_shutdown() instead of the startup-abort path, and the test
  // would otherwise pass while proving nothing about the path it claims.
  ASSERT_EQ(observed.size(), expected.size())
      << "expected exactly the fourteen records of the post-loop tail and the "
         "destructor body; a larger count means the ordered shutdown path ran "
         "too, and this test is supposed to reach the tail through the "
         "startup-abort path";
  for (std::size_t i = 0; i < expected.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_EQ(observed[i], expected[i]);
  }
  // The same check from the other direction, so a failure says which ordered
  // step appeared rather than only that the count moved. Whole step names are
  // compared, never prefixes: webview_close_destructor contains
  // "webview_close", so a substring search here would fail on a record this
  // test expects.
  // The measured close, carried out to CI in a file the gate echoes: a gtest
  // property would be dropped by ctest's --output-junit, so the number would be
  // recorded and lost. This fails the test when no completed close record
  // exists, because an absent number must not read as a fast one.
  qcore::host::test::record_teardown_close_report();
  for (const std::string ordered_step :
       {"save_state", "webview_close", "window_reset"}) {
    for (const auto& step : observed_steps) {
      EXPECT_NE(step, ordered_step)
          << "the ordered shutdown path ran in this test; it must reach the "
             "tail through the startup-abort path, where the webview was never "
             "closed";
    }
  }
}
#endif

// D-08: host.shutdown over the bridge on a real host delivers its
// reply. Before the fix the teardown ran inside the bridge
// handler, destroyed the webview, and the reply post found a
// null webview — the reply was lost. Now the teardown is posted
// to the message loop, so the reply is posted first.
TEST(HostLifecycleWin32, BridgeShutdownDeliversReply) {
  struct state {
    std::atomic<qcore::host::host*> published{nullptr};
    std::atomic<bool> create_failed{false};
    std::atomic<int> exit_code{-1};
    std::atomic<bool> finished{false};
    std::unique_ptr<qcore::host::host> retired;
  };
  auto shared = std::make_shared<state>();
  std::thread runner([shared] {
    qcore::host::host_options options;
    options.app_id = "QASSIMZ.TestHost";
    options.webview.user_data_folder =
        std::filesystem::temp_directory_path() / "qassimz-testhost-d08";
    auto created = qcore::host::host::create(options);
    if (!created.has_value()) {
      shared->create_failed.store(true, std::memory_order_release);
      shared->finished.store(true, std::memory_order_release);
      return;
    }
    auto host_instance = std::move(created).take_value();
    shared->published.store(host_instance.get(), std::memory_order_release);
    shared->exit_code.store(host_instance->run(), std::memory_order_release);
    shared->retired = std::move(host_instance);
    shared->finished.store(true, std::memory_order_release);
  });

  std::string failure;
  const auto wait_until = [](const auto& predicate, int seconds) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!predicate() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return predicate();
  };
  qcore::host::host* host_instance = nullptr;
  if (!wait_until(
          [&] {
            host_instance = shared->published.load(std::memory_order_acquire);
            return host_instance != nullptr ||
                   shared->create_failed.load(std::memory_order_acquire);
          },
          kStartupPublishSeconds) ||
      host_instance == nullptr) {
    failure = "host was not published within the startup wait (phase: create)";
  } else if (const qcore::host::test::startup_outcome startup_outcome =
                 qcore::host::test::wait_for_startup_outcome(
                     host_instance, shared->exit_code);
             startup_outcome !=
                 qcore::host::test::startup_outcome::running &&
             startup_outcome !=
                 qcore::host::test::startup_outcome::degraded) {
    // The host failed startup on its own. That is a legitimate outcome on a
    // machine this slow, so the test does not pass on it - but the failure it
    // reports must name the stall, not the test's own timeout.
    const std::string recorded =
        qcore::host::test::startup_failure_report(host_instance);
    EXPECT_NE(recorded.find("startup deadline exceeded"), std::string::npos)
        << recorded;
    EXPECT_NE(recorded.find("last hop:"), std::string::npos) << recorded;
    failure = "startup did not reach running or degraded: " + recorded + "; " +
              qcore::host::test::startup_progress_report(host_instance);
  } else {
    // The seam message must be a valid bridge envelope: step 4
    // checks "v" first, and a message without it is rejected as
    // bad_envelope before the handler runs (run #189: the
    // handler never ran, so no shutdown was ever requested).
    host_instance->simulate_web_message_for_test(
        "{\"v\":1,\"id\":\"d08-1\",\"type\":\"host.shutdown\",\"payload\":"
        "{\"confirm\":true}}");
    if (!wait_until(
            [&] {
              return shared->exit_code.load(std::memory_order_acquire) != -1;
            },
            30)) {
      failure = "run() did not return within 30s of host.shutdown (phase: shutdown)";
    }
  }
  if (shared->finished.load(std::memory_order_acquire)) {
    runner.join();
  } else {
    if (failure.empty()) {
      failure = "runner thread did not finish within the bounded waits";
    }
    runner.detach();
  }
  ASSERT_TRUE(failure.empty()) << failure;
  ASSERT_NE(shared->retired, nullptr);
  EXPECT_EQ(shared->exit_code.load(std::memory_order_acquire),
            qcore::host::kExitClean);
  const std::string reply =
      shared->retired->bridge_reply_for_id_for_test("d08-1");
  EXPECT_NE(reply.find("d08-1"), std::string::npos) << reply;
  EXPECT_NE(reply.find("shutting_down"), std::string::npos) << reply;
}

// D-07: on_degraded must not capture a stack local by reference.
// The app builds its callback over a shared cell captured by
// value; this test reproduces that wiring with real host_options
// built inside a helper, then invokes the callback after the
// helper has returned — a reference capture would dangle here.
TEST(HostLifecycleWin32, DegradedCallbackSurvivesHelperReturn) {
  struct observed {
    std::atomic<void*> owner{nullptr};
    std::atomic<bool> called{false};
  };
  auto seen = std::make_shared<observed>();
  auto cell = std::make_shared<qcore::host::host*>(nullptr);

  const auto build_options = [cell, seen] {
    qcore::host::host_options options;
    options.app_id = "QASSIMZ.TestHost";
    options.webview.user_data_folder =
        std::filesystem::temp_directory_path() / "qassimz-testhost-d07";
    options.on_degraded = [cell, seen](const std::string&) {
      qcore::host::host* const host_ptr = *cell;
      seen->owner.store(
          host_ptr != nullptr ? host_ptr->window_handle() : nullptr,
          std::memory_order_release);
      seen->called.store(true, std::memory_order_release);
    };
    return options;
  };

  qcore::host::host_options options = build_options();
  auto created = qcore::host::host::create(options);
  ASSERT_TRUE(created.has_value()) << created.error().to_string();
  auto host_instance = std::move(created).take_value();
  ASSERT_NE(host_instance, nullptr);
  *cell = host_instance.get();

  // The helper has returned; the callback must still read the
  // live cell, not a dead stack slot.
  ASSERT_TRUE(static_cast<bool>(options.on_degraded));
  options.on_degraded("test degradation");
  EXPECT_TRUE(seen->called.load(std::memory_order_acquire));
  EXPECT_EQ(seen->owner.load(std::memory_order_acquire),
            host_instance->window_handle());
}

// D-09: two degradations arriving while a box would be up raise
// exactly one box, and a shutdown requested during the box ends
// cleanly with no second delivery on the shutting-down host.
TEST(HostLifecycleWin32, DegradationBoxIsSingleAndShutdownClean) {
  struct state {
    std::atomic<qcore::host::host*> published{nullptr};
    std::atomic<bool> create_failed{false};
    std::atomic<int> exit_code{-1};
    std::atomic<bool> finished{false};
    std::atomic<int> boxes{0};
    std::unique_ptr<qcore::host::host> retired;
  };
  auto shared = std::make_shared<state>();
  std::thread runner([shared] {
    qcore::host::host_options options;
    options.app_id = "QASSIMZ.TestHost";
    options.webview.user_data_folder =
        std::filesystem::temp_directory_path() / "qassimz-testhost-d09";
    auto cell = std::make_shared<qcore::host::host*>(nullptr);
    options.on_degraded = [cell, shared](const std::string&) {
      const int box = shared->boxes.fetch_add(1) + 1;
      qcore::host::host* const host_ptr = *cell;
      if (box == 1 && host_ptr != nullptr) {
        // Simulate the modal box's nested loop: a second
        // degradation arrives, then a shutdown is requested,
        // all while the first box is "up".
        host_ptr->note_degradation_for_test("second degradation");
        static_cast<void>(host_ptr->request_shutdown());
      }
    };
    auto created = qcore::host::host::create(options);
    if (!created.has_value()) {
      shared->create_failed.store(true, std::memory_order_release);
      shared->finished.store(true, std::memory_order_release);
      return;
    }
    auto host_instance = std::move(created).take_value();
    *cell = host_instance.get();
    shared->published.store(host_instance.get(), std::memory_order_release);
    shared->exit_code.store(host_instance->run(), std::memory_order_release);
    shared->retired = std::move(host_instance);
    shared->finished.store(true, std::memory_order_release);
  });

  std::string failure;
  const auto wait_until = [](const auto& predicate, int seconds) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!predicate() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return predicate();
  };
  qcore::host::host* host_instance = nullptr;
  if (!wait_until(
          [&] {
            host_instance = shared->published.load(std::memory_order_acquire);
            return host_instance != nullptr ||
                   shared->create_failed.load(std::memory_order_acquire);
          },
          kStartupPublishSeconds) ||
      host_instance == nullptr) {
    failure = "host was not published within the startup wait (phase: create)";
  } else if (const qcore::host::test::startup_outcome startup_outcome =
                 qcore::host::test::wait_for_startup_outcome(
                     host_instance, shared->exit_code);
             startup_outcome !=
                 qcore::host::test::startup_outcome::running &&
             startup_outcome !=
                 qcore::host::test::startup_outcome::degraded) {
    // The host failed startup on its own. That is a legitimate outcome on a
    // machine this slow, so the test does not pass on it - but the failure it
    // reports must name the stall, not the test's own timeout.
    const std::string recorded =
        qcore::host::test::startup_failure_report(host_instance);
    EXPECT_NE(recorded.find("startup deadline exceeded"), std::string::npos)
        << recorded;
    EXPECT_NE(recorded.find("last hop:"), std::string::npos) << recorded;
    failure = "startup did not reach running or degraded: " + recorded + "; " +
              qcore::host::test::startup_progress_report(host_instance);
  } else {
    host_instance->note_degradation_for_test("first degradation");
    if (!wait_until(
            [&] {
              return shared->exit_code.load(std::memory_order_acquire) != -1;
            },
            30)) {
      failure = "run() did not return within 30s (phase: shutdown)";
    }
  }
  if (shared->finished.load(std::memory_order_acquire)) {
    runner.join();
  } else {
    if (failure.empty()) {
      failure = "runner thread did not finish within the bounded waits";
    }
    runner.detach();
  }
  ASSERT_TRUE(failure.empty()) << failure;
  EXPECT_EQ(shared->exit_code.load(std::memory_order_acquire),
            qcore::host::kExitClean);
  EXPECT_EQ(shared->boxes.load(std::memory_order_acquire), 1);
}

// N-01: a shutdown requested inside on_degraded — whose modal
// box pumps messages through a nested loop — must not run the
// teardown under the callback frame. The callback pumps pending
// messages itself (the box's nested loop) and requests shutdown
// from inside; the teardown is deferred until the callback has
// returned, then runs from the message loop. Asserted on the
// second queued box as well: the first box queues it and pumps
// (re-entry raises no second box), the second box requests the
// shutdown and the same deferral holds.
TEST(HostLifecycleWin32, DegradationDeliveryDefersShutdownUntilCallbackReturns) {
  struct state {
    std::atomic<qcore::host::host*> published{nullptr};
    std::atomic<bool> create_failed{false};
    std::atomic<int> exit_code{-1};
    std::atomic<bool> finished{false};
    std::atomic<int> boxes{0};
    std::atomic<bool> box1_exit_running{false};
    std::atomic<bool> box2_exit_running{false};
    std::atomic<bool> teardown_after_box2{false};
    std::unique_ptr<qcore::host::host> retired;
  };
  auto shared = std::make_shared<state>();
  std::thread runner([shared] {
    qcore::host::host_options options;
    options.app_id = "QASSIMZ.TestHost";
    options.webview.user_data_folder =
        std::filesystem::temp_directory_path() / "qassimz-testhost-n01";
    auto cell = std::make_shared<qcore::host::host*>(nullptr);
    const auto pump_messages = [] {
      const auto deadline =
          std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
      while (std::chrono::steady_clock::now() < deadline) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE) != 0) {
          TranslateMessage(&msg);
          DispatchMessageW(&msg);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
    };
    options.on_degraded = [cell, shared, pump_messages](const std::string&) {
      const int box = shared->boxes.fetch_add(1) + 1;
      qcore::host::host* const host_ptr = *cell;
      if (host_ptr == nullptr) {
        return;
      }
      if (box == 1) {
        // Queue the second box, then pump like a modal box: the
        // degradation message dispatched here must not raise a
        // second box while this callback is on the stack.
        host_ptr->note_degradation_for_test("second degradation");
        pump_messages();
        shared->box1_exit_running.store(
            host_ptr->current_state() ==
                    qcore::host::lifecycle_state::running &&
                shared->boxes.load(std::memory_order_acquire) == 1,
            std::memory_order_release);
      } else if (box == 2) {
        static_cast<void>(host_ptr->request_shutdown());
        pump_messages();
        // Flag at callback exit: the teardown must not have run
        // yet — the lifecycle is still running and run() has not
        // returned.
        shared->box2_exit_running.store(
            host_ptr->current_state() ==
                    qcore::host::lifecycle_state::running &&
                shared->exit_code.load(std::memory_order_acquire) == -1,
            std::memory_order_release);
      }
    };
    auto created = qcore::host::host::create(options);
    if (!created.has_value()) {
      shared->create_failed.store(true, std::memory_order_release);
      shared->finished.store(true, std::memory_order_release);
      return;
    }
    auto host_instance = std::move(created).take_value();
    *cell = host_instance.get();
    shared->published.store(host_instance.get(), std::memory_order_release);
    shared->exit_code.store(host_instance->run(), std::memory_order_release);
    shared->teardown_after_box2.store(
        shared->box2_exit_running.load(std::memory_order_acquire),
        std::memory_order_release);
    shared->retired = std::move(host_instance);
    shared->finished.store(true, std::memory_order_release);
  });

  std::string failure;
  const auto wait_until = [](const auto& predicate, int seconds) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!predicate() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return predicate();
  };
  qcore::host::host* host_instance = nullptr;
  if (!wait_until(
          [&] {
            host_instance = shared->published.load(std::memory_order_acquire);
            return host_instance != nullptr ||
                   shared->create_failed.load(std::memory_order_acquire);
          },
          kStartupPublishSeconds) ||
      host_instance == nullptr) {
    failure = "host was not published within the startup wait (phase: create)";
  } else if (const qcore::host::test::startup_outcome startup_outcome =
                 qcore::host::test::wait_for_startup_outcome(
                     host_instance, shared->exit_code);
             startup_outcome !=
                 qcore::host::test::startup_outcome::running &&
             startup_outcome !=
                 qcore::host::test::startup_outcome::degraded) {
    // The host failed startup on its own. That is a legitimate outcome on a
    // machine this slow, so the test does not pass on it - but the failure it
    // reports must name the stall, not the test's own timeout.
    const std::string recorded =
        qcore::host::test::startup_failure_report(host_instance);
    EXPECT_NE(recorded.find("startup deadline exceeded"), std::string::npos)
        << recorded;
    EXPECT_NE(recorded.find("last hop:"), std::string::npos) << recorded;
    failure = "startup did not reach running or degraded: " + recorded + "; " +
              qcore::host::test::startup_progress_report(host_instance);
  } else {
    host_instance->note_degradation_for_test("first degradation");
    if (!wait_until(
            [&] {
              return shared->exit_code.load(std::memory_order_acquire) != -1;
            },
            30)) {
      failure = "run() did not return within 30s (phase: shutdown)";
    }
  }
  if (shared->finished.load(std::memory_order_acquire)) {
    runner.join();
  } else {
    if (failure.empty()) {
      failure = "runner thread did not finish within the bounded waits";
    }
    runner.detach();
  }
  ASSERT_TRUE(failure.empty()) << failure;
  EXPECT_EQ(shared->exit_code.load(std::memory_order_acquire),
            qcore::host::kExitClean);
  EXPECT_EQ(shared->boxes.load(std::memory_order_acquire), 2);
  EXPECT_TRUE(shared->box1_exit_running.load(std::memory_order_acquire));
  EXPECT_TRUE(shared->box2_exit_running.load(std::memory_order_acquire));
  EXPECT_TRUE(shared->teardown_after_box2.load(std::memory_order_acquire));
}

// D-05: a post-startup storage failure queues exactly one
// degradation, and a later success re-arms the latch so the next
// failure queues a fresh one. The failure is real: the host_meta
// table is dropped under the running host, so the periodic probe
// fails; recreating it makes the probe succeed again.
TEST(HostLifecycleWin32, StorageProbeFailureQueuesOneDegradation) {
  struct state {
    std::atomic<qcore::host::host*> published{nullptr};
    std::atomic<bool> create_failed{false};
    std::atomic<int> exit_code{-1};
    std::atomic<bool> finished{false};
    std::atomic<int> degradations{0};
    std::unique_ptr<qcore::host::host> retired;
  };
  auto shared = std::make_shared<state>();
  std::thread runner([shared] {
    qcore::host::host_options options;
    options.app_id = "QASSIMZ.TestHost";
    options.webview.user_data_folder =
        std::filesystem::temp_directory_path() / "qassimz-testhost-d05";
    options.storage_root =
        std::filesystem::temp_directory_path() / "qassimz-testhost-d05-store";
    options.on_degraded = [shared](const std::string& reason) {
      if (reason.find("storage") != std::string::npos) {
        shared->degradations.fetch_add(1);
      }
    };
    auto created = qcore::host::host::create(options);
    if (!created.has_value()) {
      shared->create_failed.store(true, std::memory_order_release);
      shared->finished.store(true, std::memory_order_release);
      return;
    }
    auto host_instance = std::move(created).take_value();
    shared->published.store(host_instance.get(), std::memory_order_release);
    shared->exit_code.store(host_instance->run(), std::memory_order_release);
    shared->retired = std::move(host_instance);
    shared->finished.store(true, std::memory_order_release);
  });

  std::string failure;
  const auto wait_until = [](const auto& predicate, int seconds) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!predicate() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return predicate();
  };
  qcore::host::host* host_instance = nullptr;
  if (!wait_until(
          [&] {
            host_instance = shared->published.load(std::memory_order_acquire);
            return host_instance != nullptr ||
                   shared->create_failed.load(std::memory_order_acquire);
          },
          kStartupPublishSeconds) ||
      host_instance == nullptr) {
    failure = "host was not published within the startup wait (phase: create)";
  } else if (const qcore::host::test::startup_outcome startup_outcome =
                 qcore::host::test::wait_for_startup_outcome(
                     host_instance, shared->exit_code);
             startup_outcome !=
                 qcore::host::test::startup_outcome::running &&
             startup_outcome !=
                 qcore::host::test::startup_outcome::degraded) {
    // The host failed startup on its own. That is a legitimate outcome on a
    // machine this slow, so the test does not pass on it - but the failure it
    // reports must name the stall, not the test's own timeout.
    const std::string recorded =
        qcore::host::test::startup_failure_report(host_instance);
    EXPECT_NE(recorded.find("startup deadline exceeded"), std::string::npos)
        << recorded;
    EXPECT_NE(recorded.find("last hop:"), std::string::npos) << recorded;
    failure = "startup did not reach running or degraded: " + recorded + "; " +
              qcore::host::test::startup_progress_report(host_instance);
  } else {
    // Break storage under the running host, on the UI thread
    // (the database is single-threaded; the poll timer runs
    // there too).
    auto* storage = host_instance->storage_for_test();
    if (storage == nullptr) {
      failure = "storage runtime missing under a running host";
    } else {
      std::atomic<bool> dropped{false};
      host_instance->run_on_ui_for_test([storage, &dropped] {
        dropped.store(
            storage->database().exec("DROP TABLE host_meta").has_value(),
            std::memory_order_release);
      });
      if (!wait_until(
              [&] { return dropped.load(std::memory_order_acquire); }, 20)) {
        failure = "could not drop host_meta to break the probe";
      } else if (!wait_until(
                     [&] {
                       return shared->degradations.load(
                                  std::memory_order_acquire) >= 1;
                     },
                     20)) {
        failure = "no storage degradation within 20s of the break";
      } else {
        std::atomic<bool> repaired{false};
        host_instance->run_on_ui_for_test([storage, &repaired] {
          repaired.store(
              storage->database()
                  .exec("CREATE TABLE host_meta (key TEXT PRIMARY KEY, "
                        "value TEXT)")
                  .has_value() &&
                  storage->probe().has_value(),
              std::memory_order_release);
        });
        if (!wait_until(
                [&] { return repaired.load(std::memory_order_acquire); },
                20)) {
          failure = "probe did not recover after repair";
        } else {
          std::atomic<bool> dropped_again{false};
          host_instance->run_on_ui_for_test([storage, &dropped_again] {
            dropped_again.store(
                storage->database().exec("DROP TABLE host_meta").has_value(),
                std::memory_order_release);
          });
          if (!wait_until(
                  [&] {
                    return dropped_again.load(std::memory_order_acquire);
                  },
                  20)) {
            failure = "could not drop host_meta for the second episode";
          } else if (!wait_until(
                         [&] {
                           return shared->degradations.load(
                                      std::memory_order_acquire) >= 2;
                         },
                         20)) {
            failure = "latch did not re-arm: no second degradation";
          }
        }
      }
    }
    if (failure.empty()) {
      static_cast<void>(host_instance->request_shutdown());
      if (!wait_until(
              [&] {
                return shared->exit_code.load(std::memory_order_acquire) != -1;
              },
              30)) {
        failure = "run() did not return within 30s (phase: shutdown)";
      }
    }
  }
  if (shared->finished.load(std::memory_order_acquire)) {
    runner.join();
  } else {
    if (failure.empty()) {
      failure = "runner thread did not finish within the bounded waits";
    }
    runner.detach();
  }
  ASSERT_TRUE(failure.empty()) << failure;
  EXPECT_EQ(shared->degradations.load(std::memory_order_acquire), 2);
}

// D-22: window_handle_ must be cleared under window_handle_mutex_
// when the window is released during teardown, so a cross-thread
// request_shutdown() after destruction sees nullptr instead of a
// stale/recycled HWND.
TEST(HostLifecycleWin32,
     D22_WindowHandleClearedOnReleaseAndPostDestructionShutdownSafe) {
  struct state {
    std::atomic<qcore::host::host*> published{nullptr};
    std::unique_ptr<qcore::host::host> retired;
    std::atomic<int> exit_code{-1};
    std::atomic<bool> create_failed{false};
    std::atomic<bool> finished{false};
  };
  auto shared = std::make_shared<state>();
  std::thread runner([shared] {
    qcore::host::host_options options;
    options.app_id = "QASSIMZ.TestHost";
    options.webview.user_data_folder =
        std::filesystem::temp_directory_path() / "qassimz-testhost-d22";
    auto created = qcore::host::host::create(options);
    if (!created.has_value()) {
      shared->create_failed.store(true, std::memory_order_release);
      shared->finished.store(true, std::memory_order_release);
      return;
    }
    auto host_instance = std::move(created).take_value();
    shared->published.store(host_instance.get(), std::memory_order_release);
    shared->exit_code.store(host_instance->run(), std::memory_order_release);
    shared->retired = std::move(host_instance);
    shared->finished.store(true, std::memory_order_release);
  });

  std::string failure;
  const auto wait_until = [](const auto& predicate, int seconds) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (!predicate() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return predicate();
  };
  qcore::host::host* host_instance = nullptr;
  void* live_handle = nullptr;
  if (!wait_until(
          [&] {
            host_instance = shared->published.load(std::memory_order_acquire);
            return host_instance != nullptr ||
                   shared->create_failed.load(std::memory_order_acquire);
          },
          kStartupPublishSeconds) ||
      host_instance == nullptr) {
    failure = "host was not published within the startup wait (phase: create)";
  } else if (const qcore::host::test::startup_outcome startup_outcome =
                 qcore::host::test::wait_for_startup_outcome(
                     host_instance, shared->exit_code);
             startup_outcome !=
                 qcore::host::test::startup_outcome::running &&
             startup_outcome !=
                 qcore::host::test::startup_outcome::degraded) {
    // The host failed startup on its own. That is a legitimate outcome on a
    // machine this slow, so the test does not pass on it - but the failure it
    // reports must name the stall, not the test's own timeout.
    const std::string recorded =
        qcore::host::test::startup_failure_report(host_instance);
    EXPECT_NE(recorded.find("startup deadline exceeded"), std::string::npos)
        << recorded;
    EXPECT_NE(recorded.find("last hop:"), std::string::npos) << recorded;
    failure = "startup did not reach running or degraded: " + recorded + "; " +
              qcore::host::test::startup_progress_report(host_instance);
  } else {
    live_handle = host_instance->cached_window_handle_for_test();
    if (live_handle == nullptr) {
      failure = "cached window_handle_ was null while host was running";
    } else if (!host_instance->request_shutdown().has_value()) {
      failure = "initial request_shutdown failed";
    } else if (!wait_until(
                   [&] {
                     return shared->exit_code.load(
                                std::memory_order_acquire) != -1;
                   },
                   30)) {
      failure = "run() did not return within 30s of request_shutdown (phase: shutdown)";
    }
  }
  if (shared->finished.load(std::memory_order_acquire)) {
    runner.join();
  } else {
    if (failure.empty()) {
      failure = "runner thread did not finish within the bounded waits";
    }
    runner.detach();
  }
  ASSERT_TRUE(failure.empty()) << failure;
  ASSERT_NE(shared->retired, nullptr);
  EXPECT_NE(live_handle, nullptr);
  EXPECT_EQ(shared->exit_code.load(std::memory_order_acquire),
            qcore::host::kExitClean);
  EXPECT_EQ(shared->retired->current_state(),
            qcore::host::lifecycle_state::stopped);
  // After window release, both the cached cross-thread handle and
  // window_handle() must be cleared to nullptr.
  EXPECT_EQ(shared->retired->cached_window_handle_for_test(), nullptr);
  EXPECT_EQ(shared->retired->window_handle(), nullptr);
  // A cross-thread request_shutdown() after window destruction must
  // succeed cleanly without posting to a stale or recycled HWND.
  EXPECT_TRUE(shared->retired->request_shutdown().has_value());
  EXPECT_EQ(shared->retired->cached_window_handle_for_test(), nullptr);
}

#if defined(_WIN32)
// ORDER D (Windows-only): a stalled WebView2 start ends at the startup
// deadline with a failure naming the stalled hop, instead of waiting
// for the caller's budget to expire on a bare timeout. The stall seam
// stops the chain before the environment request; the deadline (2 s,
// far below every test budget) must end run() with kExitStartupFailure
// and the progress snapshot must name environment_requested as the
// last hop reached.
bool wait_for_state_deadline(const std::function<bool()>& predicate,
                             int seconds) {
  const auto deadline = std::chrono::steady_clock::now() +
                        std::chrono::seconds(seconds);
  while (std::chrono::steady_clock::now() < deadline) {
    if (predicate()) {
      return true;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  return predicate();
}

TEST(HostLifecycleWin32, StalledStartupDegradesInsteadOfExiting) {
  struct shared_state {
    std::atomic<qcore::host::host*> published{nullptr};
    std::atomic<bool> create_failed{false};
    std::atomic<int> exit_code{-1};
    std::atomic<bool> finished{false};
    std::unique_ptr<qcore::host::host> retired;
  };
  auto state = std::make_shared<shared_state>();
  std::thread runner([state] {
    qcore::host::host_options options;
    options.app_id = "QASSIMZ.TestHostDeadline";
    options.startup_deadline = std::chrono::milliseconds{2000};
    options.stall_environment_for_test = true;
    auto created = qcore::host::host::create(options);
    if (!created.has_value()) {
      state->create_failed.store(true, std::memory_order_release);
      state->finished.store(true, std::memory_order_release);
      return;
    }
    auto host_instance = std::move(created).take_value();
    state->published.store(host_instance.get(), std::memory_order_release);
    state->exit_code.store(host_instance->run(), std::memory_order_release);
    state->retired = std::move(host_instance);
    state->finished.store(true, std::memory_order_release);
  });

  qcore::host::host* host_instance = nullptr;
  const bool published = wait_for_state_deadline(
      [&] {
        host_instance = state->published.load(std::memory_order_acquire);
        return host_instance != nullptr ||
               state->create_failed.load(std::memory_order_acquire);
      },
      kStartupPublishSeconds);
  ASSERT_TRUE(published) << "host::create did not publish within the startup wait (phase: create)";
  ASSERT_NE(host_instance, nullptr) << "host::create failed";

  // ORDER: the web layer must never stop the editor from opening. A stalled
  // start no longer ends the process - it settles into `degraded`, the loop
  // keeps running and the verdict is readable. The deadline here is 2 s.
  const bool degraded = wait_for_state_deadline(
      [&] {
        return host_instance->startup_status_snapshot().state ==
               qcore::host::lifecycle_state::degraded;
      },
      kStartupPublishSeconds);
  ASSERT_TRUE(degraded)
      << "stalled startup did not settle into degraded within the startup "
         "wait (phase: startup); last hop: "
      << qcore::host::startup_hop_name(
             host_instance->startup_progress_for_test().last_hop);
  EXPECT_EQ(state->exit_code.load(std::memory_order_acquire), -1)
      << "a degraded host must still be running, not exited";

  const qcore::host::host::startup_status status =
      host_instance->startup_status_snapshot();
  EXPECT_EQ(status.state, qcore::host::lifecycle_state::degraded);
  EXPECT_EQ(status.progress.last_hop,
            qcore::host::startup_hop::environment_requested)
      << "the stall is before the environment request completes";
  // The deadline timer is armed a fraction of a millisecond before the
  // adapter starts its own clock, and WM_TIMER granularity is 15.6 ms, so a
  // 2000 ms timer can land one millisecond under 2000 on the clock the
  // snapshot reports (main push run 48792996045 read 1999). One timer tick
  // of slack keeps the assertion meaningful: a start that failed early
  // reports single-digit milliseconds, not 1985.
  EXPECT_GE(status.progress.elapsed_ms, 1985)
      << "the stall must run the 2 s deadline, not fail early";
  // ORDER F: the verdict the user and the support bundle read is the point of
  // the deadline, so assert the line itself - the hop, and an elapsed at or
  // above the deadline it enforced - instead of trusting that it reached a log.
  EXPECT_NE(status.failure_message.find("startup deadline exceeded"),
            std::string::npos)
      << status.failure_message;
  EXPECT_NE(status.failure_message.find("last hop: environment requested"),
            std::string::npos)
      << status.failure_message;
  EXPECT_NE(status.failure_message.find("elapsed "), std::string::npos)
      << status.failure_message;

  // A degraded host shuts down like any other live host, and the exit code is
  // clean: the user closed a window, they did not crash.
  static_cast<void>(host_instance->request_shutdown());
  const bool exited = wait_for_state_deadline(
      [&] { return state->exit_code.load(std::memory_order_acquire) != -1; },
      30);
  ASSERT_TRUE(exited) << "a degraded host did not shut down within 30 s";
  EXPECT_EQ(state->exit_code.load(std::memory_order_acquire),
            qcore::host::kExitClean);

  if (state->finished.load(std::memory_order_acquire)) {
    runner.join();
  } else {
    runner.detach();
  }
}

#endif  // defined(_WIN32)
