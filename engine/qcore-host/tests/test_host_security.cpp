// GTest suite for qcore::host::security — the WebView2 security policy
// (Phase 03, Step 2). Pins the navigation / origin / permission tables
// (§7 of the plan) as pure allow/deny predicates.
#include "gtest/gtest.h"

#include <string>
#include <vector>

#include "qcore/host/security.hpp"

namespace {

using qcore::host::security_policy;

TEST(SecurityPolicy, DefaultAllowedHostIsAppQassimzLocal) {
  const security_policy policy;
  EXPECT_EQ(policy.allowed_host, "app.qassimz.local");
  EXPECT_FALSE(policy.devtools_enabled);
}

// The default host is an OVERRIDABLE DEFAULT (Wave 2, item 4): setting
// allowed_host in the options moves the mapped origin, the navigation
// allowlist, and the origin check together — the default host is denied
// under the overridden policy, and the new host is denied under the
// default policy. (host.cpp fills in the default only when the caller
// left allowed_host empty; it never overwrites a set value.)
TEST(SecurityPolicy, AllowedHostIsOverridableThroughOptions) {
  security_policy custom;
  custom.allowed_host = "app.example.test";
  EXPECT_EQ(qcore::host::mapped_origin(custom), "https://app.example.test");
  EXPECT_TRUE(qcore::host::is_navigation_allowed(
      custom, "https://app.example.test/index.html"));
  EXPECT_TRUE(qcore::host::is_message_origin_allowed(
      custom, "https://app.example.test"));
  // The old default host is now a foreign host under this policy.
  EXPECT_FALSE(qcore::host::is_navigation_allowed(
      custom, "https://app.qassimz.local/"));
  EXPECT_FALSE(qcore::host::is_message_origin_allowed(
      custom, "https://app.qassimz.local"));
  // And the new host is foreign under the default policy.
  const security_policy defaults;
  EXPECT_FALSE(qcore::host::is_navigation_allowed(
      defaults, "https://app.example.test/"));
  EXPECT_FALSE(qcore::host::is_message_origin_allowed(
      defaults, "https://app.example.test"));
  // about:blank and the permission rule are host-independent.
  EXPECT_TRUE(
      qcore::host::is_navigation_allowed(custom, "about:blank"));
  EXPECT_FALSE(
      qcore::host::is_permission_allowed(custom, "geolocation"));
}

TEST(SecurityPolicy, MappedOriginIsHttpsHostWithNoPathOrPort) {
  const security_policy policy;
  EXPECT_EQ(qcore::host::mapped_origin(policy), "https://app.qassimz.local");
}

// ---------------------------------------------------------------------------
// Navigation (§7 rule 2): only https://<allowed_host>/* and about:blank.
// ---------------------------------------------------------------------------

TEST(SecurityNavigation, MappedHostUrlsAreAllowed) {
  const security_policy policy;
  const std::vector<std::string> allowed = {
      "https://app.qassimz.local",
      "https://app.qassimz.local/",
      "https://app.qassimz.local/index.html",
      "https://app.qassimz.local/ui/app.js?x=1",
      // Scheme and host are matched case-insensitively.
      "HTTPS://APP.QASSIMZ.LOCAL/",
  };
  for (const std::string& url : allowed) {
    EXPECT_TRUE(qcore::host::is_navigation_allowed(policy, url)) << url;
  }
}

TEST(SecurityNavigation, AboutBlankIsAllowed) {
  const security_policy policy;
  EXPECT_TRUE(qcore::host::is_navigation_allowed(policy, "about:blank"));
  EXPECT_TRUE(qcore::host::is_navigation_allowed(policy, "ABOUT:BLANK"));
}

TEST(SecurityNavigation, ExternalAndDangerousUrlsAreDenied) {
  const security_policy policy;
  const std::vector<std::string> denied = {
      "file:///C:/x.html",
      "http://app.qassimz.local/",
      "https://app.qassimz.local.evil.com/",
      "https://evil.com/",
      "https://user@app.qassimz.local/",
      "https://app.qassimz.local:443/",
      "data:text/html,<h1>x</h1>",
      "chrome://settings",
      "",
  };
  for (const std::string& url : denied) {
    EXPECT_FALSE(qcore::host::is_navigation_allowed(policy, url)) << url;
  }
}

TEST(SecurityNavigation, ChromeCrashIsDebugOnly) {
  const security_policy policy;
#ifndef NDEBUG
  // Debug builds allow chrome://crash for the renderer-crash operational
  // test; Release builds deny it like any other chrome:// URL.
  EXPECT_TRUE(
      qcore::host::is_navigation_allowed(policy, "chrome://crash"));
#else
  EXPECT_FALSE(
      qcore::host::is_navigation_allowed(policy, "chrome://crash"));
#endif
}

// ---------------------------------------------------------------------------
// Origin (§7 rule 12): the message origin must equal the mapped host
// origin — no path, no port. Scheme and host are ASCII case-insensitive,
// per URL rules (like the navigation check above); WebView2 reports the
// origin lowercased, so this only matters for robustness.
// ---------------------------------------------------------------------------

TEST(SecurityOrigin, ExactMappedOriginIsAllowed) {
  const security_policy policy;
  EXPECT_TRUE(qcore::host::is_message_origin_allowed(
      policy, "https://app.qassimz.local"));
  // Uppercase scheme/host denotes the same origin.
  EXPECT_TRUE(qcore::host::is_message_origin_allowed(
      policy, "HTTPS://APP.QASSIMZ.LOCAL"));
}

TEST(SecurityOrigin, NearMissOriginsAreDenied) {
  const security_policy policy;
  const std::vector<std::string> denied = {
      "https://app.qassimz.local/",  // trailing slash
      "http://app.qassimz.local",    // wrong scheme
      "https://evil.com",
      "",                                     // empty
      "https://app.qassimz.local:443",         // port
      "https://app.qassimz.local.evil.com",    // suffix host
  };
  for (const std::string& origin : denied) {
    EXPECT_FALSE(qcore::host::is_message_origin_allowed(policy, origin))
        << origin;
  }
}

// ---------------------------------------------------------------------------
// Permissions (§7 rule 4): v1 denies ALL permissions, always.
// ---------------------------------------------------------------------------

TEST(SecurityPermission, EveryPermissionKindIsDenied) {
  const security_policy policy;
  const std::vector<std::string> kinds = {
      "geolocation", "camera", "microphone",
      "notifications", "clipboard", "fullscreen", "",
  };
  for (const std::string& kind : kinds) {
    EXPECT_FALSE(qcore::host::is_permission_allowed(policy, kind)) << kind;
  }
}

// ---------------------------------------------------------------------------
// Pinned WebView2 settings (PR C, V0_2_1 item 3): every field of
// webview_settings_policy is asserted for both devtools values, so a
// value change anywhere in the policy fails here. The put_* calls that
// apply these values live in webview.cpp (unobservable headlessly);
// the values themselves are what this suite pins.
// ---------------------------------------------------------------------------

TEST(WebViewSettingsPolicy, ReleaseDefaultsPinEverySetting) {
  const security_policy policy;  // devtools_enabled = false
  const qcore::host::webview_settings_policy settings =
      qcore::host::webview_settings_for(policy);
  EXPECT_FALSE(settings.are_default_context_menus_enabled);
  EXPECT_FALSE(settings.are_default_script_dialogs_enabled);
  EXPECT_FALSE(settings.are_dev_tools_enabled);
  EXPECT_FALSE(settings.is_zoom_control_enabled);
  EXPECT_FALSE(settings.is_status_bar_enabled);
  EXPECT_TRUE(settings.is_script_enabled);
  EXPECT_FALSE(settings.are_host_objects_allowed);
  EXPECT_FALSE(settings.is_built_in_error_page_enabled);
  EXPECT_TRUE(settings.is_web_message_enabled);
  EXPECT_FALSE(settings.are_browser_accelerator_keys_enabled);
  EXPECT_FALSE(settings.is_general_autofill_enabled);
  EXPECT_FALSE(settings.is_password_autosave_enabled);
  EXPECT_FALSE(settings.is_pinch_zoom_enabled);
  EXPECT_FALSE(settings.is_swipe_navigation_enabled);
}

TEST(WebViewSettingsPolicy, DevtoolsFlagFlowsIntoDevToolsAndAcceleratorKeys) {
  security_policy policy;
  policy.devtools_enabled = true;
  const qcore::host::webview_settings_policy settings =
      qcore::host::webview_settings_for(policy);
  EXPECT_TRUE(settings.are_dev_tools_enabled);
  EXPECT_TRUE(settings.are_browser_accelerator_keys_enabled);
  // The devtools flag touches ONLY those two fields (§7 rule 8).
  EXPECT_FALSE(settings.are_default_context_menus_enabled);
  EXPECT_FALSE(settings.are_default_script_dialogs_enabled);
  EXPECT_FALSE(settings.is_zoom_control_enabled);
  EXPECT_FALSE(settings.is_status_bar_enabled);
  EXPECT_TRUE(settings.is_script_enabled);
  EXPECT_FALSE(settings.are_host_objects_allowed);
  EXPECT_FALSE(settings.is_built_in_error_page_enabled);
  EXPECT_TRUE(settings.is_web_message_enabled);
  EXPECT_FALSE(settings.is_general_autofill_enabled);
  EXPECT_FALSE(settings.is_password_autosave_enabled);
  EXPECT_FALSE(settings.is_pinch_zoom_enabled);
  EXPECT_FALSE(settings.is_swipe_navigation_enabled);
}

TEST(WebViewSettingsPolicy, StructDefaultsMatchTheReleasePolicy) {
  // The struct's own defaults ARE the release policy: webview_settings_for
  // only overrides the devtools-gated pair. Pinning the defaults here
  // catches a default flip even if webview_settings_for grows logic.
  const qcore::host::webview_settings_policy settings;
  EXPECT_FALSE(settings.are_default_context_menus_enabled);
  EXPECT_FALSE(settings.are_default_script_dialogs_enabled);
  EXPECT_FALSE(settings.are_dev_tools_enabled);
  EXPECT_FALSE(settings.is_zoom_control_enabled);
  EXPECT_FALSE(settings.is_status_bar_enabled);
  EXPECT_TRUE(settings.is_script_enabled);
  EXPECT_FALSE(settings.are_host_objects_allowed);
  EXPECT_FALSE(settings.is_built_in_error_page_enabled);
  EXPECT_TRUE(settings.is_web_message_enabled);
  EXPECT_FALSE(settings.are_browser_accelerator_keys_enabled);
  EXPECT_FALSE(settings.is_general_autofill_enabled);
  EXPECT_FALSE(settings.is_password_autosave_enabled);
  EXPECT_FALSE(settings.is_pinch_zoom_enabled);
  EXPECT_FALSE(settings.is_swipe_navigation_enabled);
}

}  // namespace
