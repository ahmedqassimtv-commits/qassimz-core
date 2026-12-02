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
#include <string_view>

namespace qcore::host {

// The default virtual host (plan §10 Q1) — the SINGLE canonical
// definition of this value. security_policy::allowed_host defaults to
// it, and the host fills it in only when the caller left allowed_host
// empty (host.cpp); any non-empty allowed_host the app sets in its
// options is used as-is, everywhere (virtual-host mapping in webview.cpp,
// navigation/origin predicates below, the fallback URL in host.cpp, and
// the bridge's origin check). It is an OVERRIDABLE DEFAULT, not a
// hardcoded assumption: a future app rebrands by setting allowed_host
// in its options, with no qcore-host edit.
inline constexpr std::string_view kDefaultAllowedHost = "app.qassimz.local";

struct security_policy {
  std::string allowed_host = std::string(kDefaultAllowedHost);  // the ONLY host the UI may use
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

// The pinned WebView2 settings as pure data (PR C, V0_2_1 item 3).
//
// Why a struct: the put_* calls live inside the Win32 adapter
// (webview.cpp) and cannot be observed by the headless fake, so the
// VALUES are decided here — one bool per pinned setting — and pinned by
// unit tests. webview.cpp builds this policy once and applies it
// field-by-field with one checked() per field; a refactor that changes
// a value fails a test, and a refactor that drops a put_* is caught by
// review (the apply block stays a flat, greppable list).
//
// Disposition of every settings interface in the pinned SDK
// (1.0.4370.26), audited against Microsoft's documented defaults:
//   pinned below — every setting whose default would otherwise leave a
//     browser surface open in a fixed local UI;
//   deliberately left at the WebView2 default (documented in
//     webview.hpp): UserAgent (Settings2 — a compat/fingerprinting
//     decision, not a security toggle), HiddenPdfToolbarItems
//     (Settings7 — no PDF surface; downloads are cancelled by §7
//     rule 7), IsNonClientRegionSupportEnabled (Settings8 — opt-in
//     app-region CSS feature, unused, already false),
//     IsReputationCheckingRequired (Settings9 — SmartScreen is
//     protective; disabling it would weaken the host, and only
//     mapped-host navigations occur).
struct webview_settings_policy {
  // ICoreWebView2Settings (base).
  bool are_default_context_menus_enabled = false;   // §7 rule 5
  bool are_default_script_dialogs_enabled = false;  // §7 rule 6
  bool are_dev_tools_enabled = false;               // §7 rule 8 (Debug only)
  bool is_zoom_control_enabled = false;             // §7 rule 9
  bool is_status_bar_enabled = false;               // §7 rule 10
  bool is_script_enabled = true;                    // §7 rule 11 (local UI needs JS)
  bool are_host_objects_allowed = false;            // §7 rule 16 (messages only)
  // Default TRUE in WebView2: with it enabled, a navigation/render
  // failure shows Edge's built-in error page inside the host window.
  // Disabled so failures surface through the host's own fallback page
  // and recovery FSM instead (see webview.hpp for the residual
  // blank-page case).
  bool is_built_in_error_page_enabled = false;
  // Default TRUE and relied on by the bridge; pinned explicitly so the
  // dependency is visible. Message origins are gated separately by
  // is_message_origin_allowed (§7 rule 12) before any handler runs.
  bool is_web_message_enabled = true;
  // ICoreWebView2Settings3.
  bool are_browser_accelerator_keys_enabled = false;  // §7 rule 8 (Debug only)
  // ICoreWebView2Settings4. General autofill defaults TRUE: the local
  // UI has no forms for Edge to fill, and enabling it would collect
  // profile data and show suggestion UI. Password autosave already
  // defaults FALSE, but the value is profile-shared, so it is pinned
  // explicitly to remove any profile-level drift.
  bool is_general_autofill_enabled = false;
  bool is_password_autosave_enabled = false;
  // ICoreWebView2Settings5. Pinch zoom defaults TRUE; disabled for the
  // same reason as the zoom control (§7 rule 9: the layout is fixed
  // and DPI scaling is the host's job).
  bool is_pinch_zoom_enabled = false;
  // ICoreWebView2Settings6. Swipe navigation defaults TRUE; swipe
  // back/forward and pull-to-refresh gestures have no place in a
  // fixed local UI.
  bool is_swipe_navigation_enabled = false;
};

// The single place the pinned values are decided: the security
// policy's devtools flag flows into DevTools + accelerator keys
// (§7 rule 8); every other value is constant.
webview_settings_policy webview_settings_for(const security_policy& policy);

}  // namespace qcore::host
