// GTest suite for qcore::host::security — the WebView2 security policy
// (Phase 03, Step 2). Pins the navigation / origin / permission tables
// (§7 of the plan) as pure allow/deny predicates.
#include "gtest/gtest.h"

#include <string>
#include <vector>

#include "qcore/host/activation.hpp"
#include "qcore/host/host.hpp"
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
// Origin (§7 rule 12): the message source's scheme + authority must be
// https://<allowed_host> — no userinfo, no port. WebView2's get_Source
// returns the sender's document URI (https://app.qassimz.local/,
// .../fallback.html), not a serialized origin, so path, query, and
// fragment after the authority are ignored. Scheme and host are ASCII
// case-insensitive, per URL rules (like the navigation check above);
// WebView2 reports the source lowercased, so this only matters for
// robustness.
// ---------------------------------------------------------------------------

TEST(SecurityOrigin, MappedHostDocumentUrisAreAllowed) {
  const security_policy policy;
  const std::vector<std::string> allowed = {
      "https://app.qassimz.local",
      // Uppercase scheme/host denotes the same origin.
      "HTTPS://APP.QASSIMZ.LOCAL",
      // The document URIs get_Source actually returns.
      "https://app.qassimz.local/",
      "https://app.qassimz.local/fallback.html",
      // Path, query, and fragment do not change the origin.
      "https://app.qassimz.local/index.html?x=1#top",
  };
  for (const std::string& origin : allowed) {
    EXPECT_TRUE(qcore::host::is_message_origin_allowed(policy, origin))
        << origin;
  }
}

TEST(SecurityOrigin, NearMissOriginsAreDenied) {
  const security_policy policy;
  const std::vector<std::string> denied = {
      "http://app.qassimz.local",              // wrong scheme
      "https://evil.com",
      "",                                      // empty
      "https://app.qassimz.local:443",         // port
      "https://app.qassimz.local.evil.com",    // suffix host
      "https://user@app.qassimz.local",        // userinfo
      "https://app.qassimz.local\\@evil.com",  // backslash + userinfo
      "https:\\\\app.qassimz.local",           // backslash separator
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

// ---------------------------------------------------------------------------
// Runtime floor (PR C, V0_2_1 item 4): parser + comparison on real
// version strings, and the startup-error -> exit-code mapping.
// ---------------------------------------------------------------------------

TEST(RuntimeVersion, ParsesAPlainFourComponentVersion) {
  const auto parsed = qcore::host::parse_runtime_version("158.0.4370.45");
  ASSERT_TRUE(parsed.has_value());
  // value_or (not .value()): clang-tidy's unchecked-optional-access
  // does not recognize the ASSERT_TRUE guard on a function-returned
  // optional; the zero fallback still fails every EXPECT below if
  // the parse ever regresses.
  const qcore::host::runtime_version version =
      parsed.value_or(qcore::host::runtime_version{});
  EXPECT_EQ(version.major, 158U);
  EXPECT_EQ(version.minor, 0U);
  EXPECT_EQ(version.build, 4370U);
  EXPECT_EQ(version.patch, 45U);
}

TEST(RuntimeVersion, ChannelSuffixIsIgnored) {
  // GetAvailableCoreWebView2BrowserVersionString appends the channel
  // name for non-stable channels (" beta" / " dev" / " canary");
  // only the version part is respected.
  for (const std::string text :
       {"120.0.2210.91 beta", "121.0.2277.4 dev", "122.0.2365.5 canary"}) {
    const auto parsed = qcore::host::parse_runtime_version(text);
    ASSERT_TRUE(parsed.has_value()) << text;
    const qcore::host::runtime_version version =
        parsed.value_or(qcore::host::runtime_version{});
    EXPECT_GE(version.major, 120U) << text;
  }
  const auto beta = qcore::host::parse_runtime_version("120.0.2210.91 beta");
  ASSERT_TRUE(beta.has_value());
  const qcore::host::runtime_version beta_version =
      beta.value_or(qcore::host::runtime_version{});
  EXPECT_EQ(beta_version.build, 2210U);
  EXPECT_EQ(beta_version.patch, 91U);
}

TEST(RuntimeVersion, MissingTrailingComponentsReadAsZero) {
  const auto parsed = qcore::host::parse_runtime_version("94.0.992");
  ASSERT_TRUE(parsed.has_value());
  const qcore::host::runtime_version version =
      parsed.value_or(qcore::host::runtime_version{});
  EXPECT_EQ(version.major, 94U);
  EXPECT_EQ(version.patch, 0U);
}

TEST(RuntimeVersion, MalformedStringsAreRejected) {
  const std::vector<std::string> malformed = {
      "",           // empty
      " ",          // only a channel separator
      "beta",       // no numeric part
      "94..992.31", // empty component
      "94.0.992.",  // trailing dot
      ".94.0.992",  // leading dot
      "94.0.992.31.1",          // five components
      "94.0.992.31garbage",     // junk inside a component
      "94.0.992.-1",            // sign is not a digit
      "99999999999999999999.0", // component overflows uint32_t
      "94,0,992,31",            // wrong separator
  };
  for (const std::string& text : malformed) {
    EXPECT_FALSE(qcore::host::parse_runtime_version(text).has_value())
        << text;
  }
}

TEST(RuntimeVersion, FloorIsTheSettings6IntroductionVersion) {
  // ICoreWebView2Settings6 (the highest pinned interface) shipped in
  // SDK 1.0.992.28 with Runtime 94.0.992.31.
  EXPECT_EQ(qcore::host::kMinimumRuntimeVersion.major, 94U);
  EXPECT_EQ(qcore::host::kMinimumRuntimeVersion.minor, 0U);
  EXPECT_EQ(qcore::host::kMinimumRuntimeVersion.build, 992U);
  EXPECT_EQ(qcore::host::kMinimumRuntimeVersion.patch, 31U);
}

TEST(RuntimeVersion, AtLeastComparesLexicographically) {
  const qcore::host::runtime_version floor = qcore::host::kMinimumRuntimeVersion;
  EXPECT_TRUE(qcore::host::runtime_version_at_least(floor, floor));
  EXPECT_TRUE(qcore::host::runtime_version_at_least(
      qcore::host::runtime_version{94, 0, 992, 32}, floor));
  EXPECT_TRUE(qcore::host::runtime_version_at_least(
      qcore::host::runtime_version{94, 0, 993, 0}, floor));
  EXPECT_TRUE(qcore::host::runtime_version_at_least(
      qcore::host::runtime_version{95, 0, 0, 0}, floor));
  EXPECT_TRUE(qcore::host::runtime_version_at_least(
      qcore::host::runtime_version{158, 0, 4370, 45}, floor));
  EXPECT_FALSE(qcore::host::runtime_version_at_least(
      qcore::host::runtime_version{94, 0, 992, 30}, floor));
  EXPECT_FALSE(qcore::host::runtime_version_at_least(
      qcore::host::runtime_version{94, 0, 991, 99}, floor));
  // The Settings4/5 introduction Runtime (92.0.902.78) is below the
  // floor: Settings6 is what raises it.
  EXPECT_FALSE(qcore::host::runtime_version_at_least(
      qcore::host::runtime_version{92, 0, 902, 78}, floor));
  EXPECT_FALSE(qcore::host::runtime_version_at_least(
      qcore::host::runtime_version{93, 9, 9999, 99}, floor));
}

TEST(StartupExitCode, MissingAndTooOldRuntimeExitThree) {
  const qcore::error missing = qcore::make_error(
      qcore::host::kErrorWebView2RuntimeMissing, "missing", "host.webview");
  EXPECT_EQ(qcore::host::exit_code_for_startup_error(missing),
            qcore::host::kExitRuntimeMissing);
  const qcore::error too_old = qcore::make_error(
      qcore::host::kErrorWebView2RuntimeTooOld, "too old", "host.webview");
  EXPECT_EQ(qcore::host::exit_code_for_startup_error(too_old),
            qcore::host::kExitRuntimeMissing);
  // The same numeric code under another category (qcore.ipc) must not be
  // misclassified as a missing WebView2 Runtime: classification is by
  // category and code together, never by the number alone.
  const qcore::error ipc_collision = qcore::make_error(
      qcore::host::kErrorWebView2RuntimeMissing, "ipc error", "qcore.ipc");
  EXPECT_EQ(qcore::host::exit_code_for_startup_error(ipc_collision),
            qcore::host::kExitStartupFailure);
}

TEST(StartupExitCode, EveryOtherStartupErrorExitsOne) {
  // Includes the unparseable-version path (kInternal): a version
  // string we cannot read is a startup failure, never a guess at
  // "too old".
  const std::vector<int> codes = {qcore::errors::kOk,
                                  qcore::errors::kNotFound,
                                  qcore::errors::kInvalidArgument,
                                  qcore::errors::kIoError,
                                  qcore::errors::kUnsupported,
                                  qcore::errors::kInternal,
                                  qcore::host::kActivationBadRecord};
  for (const int code : codes) {
    const qcore::error error = qcore::make_error(code, "x", "test");
    EXPECT_EQ(qcore::host::exit_code_for_startup_error(error),
              qcore::host::kExitStartupFailure)
        << code;
  }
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

// HOST-02: iframe navigations follow the same policy as top-level.
TEST(FrameNavigation, IframeNavigationPolicyBlocked) {
  const qcore::host::security_policy policy;
  EXPECT_TRUE(qcore::host::is_frame_navigation_allowed(
      policy, "https://app.qassimz.local/page"));
  EXPECT_TRUE(
      qcore::host::is_frame_navigation_allowed(policy, "about:blank"));
  EXPECT_FALSE(qcore::host::is_frame_navigation_allowed(
      policy, "https://evil.example/frame"));
  EXPECT_FALSE(qcore::host::is_frame_navigation_allowed(
      policy, "http://app.qassimz.local/page"));
  EXPECT_FALSE(qcore::host::is_frame_navigation_allowed(
      policy, "data:text/html,<script>1</script>"));
  EXPECT_FALSE(qcore::host::is_frame_navigation_allowed(
      policy, "javascript:alert(1)"));
  EXPECT_FALSE(qcore::host::is_frame_navigation_allowed(
      policy, "https://app.qassimz.local.evil.example/"));
}

// HOST-05: loggable URL form is origin-only.
TEST(UrlOriginForLog, HostLogRedactsUrlQueryAndPath) {
  EXPECT_EQ(qcore::host::url_origin_for_log(
                "https://app.qassimz.local/secret/path?token=abc#frag"),
            "https://app.qassimz.local");
  EXPECT_EQ(qcore::host::url_origin_for_log(
                "https://user:pass@app.qassimz.local:8443/x?y=1"),
            "https://app.qassimz.local:8443");
  EXPECT_EQ(qcore::host::url_origin_for_log("about:blank"), "about:");
  EXPECT_EQ(qcore::host::url_origin_for_log("data:text/html,hi"), "data:");
  EXPECT_EQ(qcore::host::url_origin_for_log("not a url"), "<invalid-url>");
}

// HOST-07: app_id validation.
TEST(AppIdValidation, RejectsTraversalSeparatorsAndReservedNames) {
  EXPECT_TRUE(qcore::host::validate_app_id("my-app").has_value());
  EXPECT_TRUE(qcore::host::validate_app_id("QASSIMZ.Host").has_value());
  EXPECT_FALSE(qcore::host::validate_app_id("").has_value());
  EXPECT_FALSE(qcore::host::validate_app_id("..").has_value());
  EXPECT_FALSE(qcore::host::validate_app_id(".").has_value());
  EXPECT_FALSE(qcore::host::validate_app_id("my-app.").has_value());
  EXPECT_FALSE(qcore::host::validate_app_id("my-app ").has_value());
  EXPECT_FALSE(qcore::host::validate_app_id("a/../b").has_value());
  EXPECT_FALSE(qcore::host::validate_app_id("a/b").has_value());
  EXPECT_FALSE(qcore::host::validate_app_id("a\\b").has_value());
  EXPECT_FALSE(qcore::host::validate_app_id("C:evil").has_value());
  EXPECT_FALSE(qcore::host::validate_app_id(std::string("a\x01" "b"))
                   .has_value());
  EXPECT_FALSE(qcore::host::validate_app_id(std::string(129, 'a'))
                   .has_value());
  EXPECT_TRUE(qcore::host::validate_app_id(std::string(128, 'a'))
                  .has_value());
  EXPECT_FALSE(qcore::host::validate_app_id("CON").has_value());
  EXPECT_FALSE(qcore::host::validate_app_id("nul.txt").has_value());
  EXPECT_FALSE(qcore::host::validate_app_id("com1").has_value());
  EXPECT_FALSE(qcore::host::validate_app_id("LPT9").has_value());
  EXPECT_TRUE(qcore::host::validate_app_id("console").has_value());
  EXPECT_TRUE(qcore::host::validate_app_id("com10").has_value());
}
