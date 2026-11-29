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
#include <optional>
#include <string>

#include "qcore/host/host.hpp"
#include "qcore/host/security.hpp"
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
