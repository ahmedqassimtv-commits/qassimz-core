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

#include "qcore/host/host.hpp"
#include "qcore/host/security.hpp"
#include "qcore/host/webview.hpp"
#include "qcore/host/window.hpp"

namespace {

using qcore::host::host_options;
using qcore::host::security_policy;
using qcore::host::window_options;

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
        std::chrono::steady_clock::now() + std::chrono::seconds(20);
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
      failure = "host was not published within 20s";
    } else {
      // Request shutdown as soon as the lifecycle leaves `created`
      // (starting or running): either path must end the loop.
      const auto startup_deadline =
          std::chrono::steady_clock::now() + std::chrono::seconds(20);
      while (host_instance->current_state() ==
                 qcore::host::lifecycle_state::created &&
             std::chrono::steady_clock::now() < startup_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      }
      if (host_instance->current_state() ==
          qcore::host::lifecycle_state::created) {
        failure = "lifecycle never left `created` within 20s";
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
              "run() did not return within 30s of request_shutdown; state=" +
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
    failure = "destroy did not complete within 30s";
  }
  if (state->finished.load(std::memory_order_acquire)) {
    runner.join();
  } else {
    runner.detach();
  }
  ASSERT_TRUE(failure.empty()) << failure;
}
#endif
