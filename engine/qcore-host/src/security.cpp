// qcore::host::security — WebView2 security policy (Phase 3, Step 2).
//
// Pure allow/deny predicates, headless-testable. Enforcement (hooking
// these predicates into WebView2 events) happens in Step 3 (webview.cpp);
// this step only proves the policy table (§7 of the plan).
//
// Navigation rule (§7 rule 2): allow ONLY `https://<allowed_host>/*` and
// `about:blank` (plus the Debug-only `chrome://crash` URL, allowed only
// in non-NDEBUG builds for the renderer-crash operational test).
// Origin rule (§7 rule 12): the message origin must equal the mapped host
// origin exactly (`https://<allowed_host>`, no path, no port).
// Permission rule (§7 rule 4): v1 denies ALL permissions, always.

#include "qcore/host/security.hpp"

#include <string>
#include <string_view>

namespace qcore::host {
namespace {

// ASCII-only lowercase (host/scheme comparison must not depend on locale).
std::string to_lower_ascii(std::string_view text) {
  std::string lowered;
  lowered.reserve(text.size());
  for (const char c : text) {
    if (c >= 'A' && c <= 'Z') {
      lowered.push_back(static_cast<char>(c - 'A' + 'a'));
    } else {
      lowered.push_back(c);
    }
  }
  return lowered;
}

bool equals_ignore_case_ascii(std::string_view lhs, std::string_view rhs) {
  if (lhs.size() != rhs.size()) {
    return false;
  }
  return to_lower_ascii(lhs) == to_lower_ascii(rhs);
}

// Splits a URL of the form "<scheme>://<authority><rest>" into its scheme
// (lowercased) and authority (as written). Returns false when the URL does
// not have a "://" separator at all.
bool split_scheme_authority(std::string_view url, std::string& scheme_out,
                            std::string_view& authority_out) {
  const std::size_t colon = url.find(':');
  if (colon == std::string_view::npos) {
    return false;
  }
  if (url.size() < colon + 3 || url.substr(colon + 1, 2) != "//") {
    return false;
  }
  scheme_out = to_lower_ascii(url.substr(0, colon));
  const std::string_view after_slashes = url.substr(colon + 3);
  const std::size_t end = after_slashes.find_first_of("/?#");
  authority_out = (end == std::string_view::npos)
                      ? after_slashes
                      : after_slashes.substr(0, end);
  return true;
}

}  // namespace

std::string mapped_origin(const security_policy& policy) {
  return "https://" + policy.allowed_host;
}

bool is_navigation_allowed(const security_policy& policy,
                           const std::string& url) {
  // about:blank — exact match, case-insensitive, nothing after it.
  if (equals_ignore_case_ascii(url, "about:blank")) {
    return true;
  }

#ifndef NDEBUG
  // Debug-only renderer-crash URL for the operational test (§7 rule 2 /
  // §6.3 host.debug_crash_renderer). Denied in NDEBUG builds below.
  if (equals_ignore_case_ascii(url, "chrome://crash")) {
    return true;
  }
#endif

  // https://<allowed_host>/* — scheme and host case-insensitive, and the
  // authority must be exactly the allowed host: no userinfo ('@') and no
  // port (':'), so https://user@app.qassimz.local/ and
  // https://app.qassimz.local:443/ are both denied. A host that merely
  // ends with the allowed host (app.qassimz.local.evil.com) is denied by
  // the exact equality check. Anything after the authority (path, query,
  // fragment) is part of the mapped host, so it is allowed.
  std::string scheme;
  std::string_view authority;
  if (!split_scheme_authority(url, scheme, authority)) {
    return false;
  }
  if (scheme != "https") {
    return false;
  }
  if (authority.empty()) {
    return false;
  }
  if (authority.find('@') != std::string_view::npos ||
      authority.find(':') != std::string_view::npos) {
    return false;
  }
  return equals_ignore_case_ascii(authority, policy.allowed_host);
}

bool is_message_origin_allowed(const security_policy& policy,
                               const std::string& origin) {
  // Exact match only: "https://<allowed_host>" — no trailing slash, no
  // path, no port, no http scheme, no other host. Scheme and host are
  // compared case-insensitively.
  return equals_ignore_case_ascii(origin, mapped_origin(policy));
}

bool is_permission_allowed(const security_policy& policy,
                           const std::string& permission_kind) {
  // v1 denies ALL permissions, always (§7 rule 4). Both parameters are
  // intentionally unused.
  (void)policy;
  (void)permission_kind;
  return false;
}

webview_settings_policy webview_settings_for(
    const security_policy& policy) {
  // Every value comes from the struct's defaults except the two
  // devtools-gated fields (§7 rule 8). Field-by-field assignment (not
  // aggregate initialization) so adding a field to the struct cannot
  // silently shift values here.
  webview_settings_policy settings;
  settings.are_dev_tools_enabled = policy.devtools_enabled;
  settings.are_browser_accelerator_keys_enabled = policy.devtools_enabled;
  return settings;
}

}  // namespace qcore::host
