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

}  // namespace
