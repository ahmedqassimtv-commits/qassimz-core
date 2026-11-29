// qcore::host::security — WebView2 security policy (Phase 3, Step 2).
//
// Pure allow/deny predicates, headless-testable. Enforcement (hooking these
// predicates into WebView2 events) happens in Step 3 (webview.cpp); this
// step only proves the policy table (§7 of the plan).
//
// Navigation rule (§7 rule 2): allow ONLY `https://<allowed_host>/*` and
// `about:blank`. Everything else is denied — `file://`, external http(s),
// `data:`, `chrome://` (except the Debug-only `chrome://crash` URL, allowed
// only in non-NDEBUG builds for the renderer-crash operational test).
// Origin rule (§7 rule 12 / §6.2 step 1): the message origin must equal the
// mapped host origin exactly (`https://<allowed_host>`, no path, no port).
// Permission rule (§7 rule 4): v1 denies ALL permissions, always.
#pragma once

#include <string>

namespace qcore::host {

struct security_policy {
  std::string allowed_host = "app.qassimz.local";  // the ONLY host the UI may use
  std::string user_data_folder;  // isolated, per-app (see §7 rule 13)
  bool devtools_enabled = false;  // true in Debug builds only
};

// The single allowed message origin for a policy:
// "https://" + allowed_host (no trailing slash, no path).
std::string mapped_origin(const security_policy& policy);

// §7 rule 2 — navigation allow/deny predicate.
bool is_navigation_allowed(const security_policy& policy,
                           const std::string& url);

// §7 rule 12 — message-origin allow/deny predicate.
bool is_message_origin_allowed(const security_policy& policy,
                               const std::string& origin);

// §7 rule 4 — always false in v1 (no permission allowlist).
bool is_permission_allowed(const security_policy& policy,
                           const std::string& permission_kind);

}  // namespace qcore::host
