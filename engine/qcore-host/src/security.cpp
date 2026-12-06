// qcore::host::security — WebView2 security policy (Phase 3, Step 2).
//
// Pure allow/deny predicates, headless-testable. Enforcement (hooking
// these predicates into WebView2 events) happens in Step 3 (webview.cpp);
// this step only proves the policy table (§7 of the plan).
//
// Navigation rule (§7 rule 2): allow ONLY `https://<allowed_host>/*` and
// `about:blank` (plus the Debug-only `chrome://crash` URL, allowed only
// in non-NDEBUG builds for the renderer-crash operational test).
// Origin rule (§7 rule 12): the message source's scheme + authority must
// be `https://<allowed_host>` (no userinfo, no port). WebView2 reports
// the sender's document URI, so any path/query/fragment after the
// authority is ignored.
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

qcore::result<void> validate_app_id(std::string_view app_id) {
  const auto invalid = [](const char* reason) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        std::string("app_id is invalid: ") + reason, "host.security"));
  };
  if (app_id.empty()) {
    return invalid("must not be empty");
  }
  if (app_id.size() > 128U) {
    return invalid("longer than 128 characters");
  }
  if (app_id == "." ||
      app_id.find("..") != std::string_view::npos) {
    return invalid("path traversal is not allowed");
  }
  // Windows strips a trailing dot or space from path segments,
  // so "my-app." / "my-app " would silently alias "my-app" as a
  // directory name — reject both instead of letting two ids map
  // to one folder.
  if (app_id.back() == '.' || app_id.back() == ' ') {
    return invalid("must not end with a dot or space");
  }
  for (const char ch : app_id) {
    const auto uc = static_cast<unsigned char>(ch);
    if (ch == '/' || ch == '\\' || ch == ':') {
      return invalid("path separators and ':' are not allowed");
    }
    if (uc < 0x20U || uc == 0x7FU) {
      return invalid("control characters are not allowed");
    }
  }
  std::string stem(app_id.substr(0, app_id.find('.')));
  for (char& ch : stem) {
    if (ch >= 'a' && ch <= 'z') {
      ch = static_cast<char>(ch - 'a' + 'A');
    }
  }
  const bool reserved =
      stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" ||
      (stem.size() == 4U &&
       (stem.rfind("COM", 0) == 0 || stem.rfind("LPT", 0) == 0) &&
       stem[3] >= '0' && stem[3] <= '9');
  if (reserved) {
    return invalid("reserved Windows device name");
  }
  return qcore::result<void>::ok();
}

bool is_frame_navigation_allowed(const security_policy& policy,
                                 const std::string& url) {
  return is_navigation_allowed(policy, url);
}

std::string url_origin_for_log(const std::string& url) {
  std::string scheme;
  std::string_view authority;
  if (!split_scheme_authority(url, scheme, authority)) {
    const std::size_t colon = url.find(':');
    if (colon == std::string_view::npos) {
      return "<invalid-url>";
    }
    return to_lower_ascii(url.substr(0, colon)) + ":";
  }
  // Strip any userinfo: only host[:port] is loggable.
  const std::size_t at = authority.rfind('@');
  const std::string_view host_port =
      at == std::string_view::npos ? authority : authority.substr(at + 1);
  return scheme + "://" + std::string(host_port);
}

bool is_message_origin_allowed(const security_policy& policy,
                               const std::string& origin) {
  // WebView2's get_Source returns the sender's document URI
  // (https://<allowed_host>/, .../fallback.html), not a serialized
  // origin, so the comparison is on scheme + authority only: the
  // scheme must be https and the authority must equal the allowed
  // host (ASCII case-insensitive); path, query, and fragment are
  // ignored. An empty authority, userinfo ('@'), or a port (':')
  // never matches — the mapped host has neither.
  std::string scheme;
  std::string_view authority;
  if (!split_scheme_authority(origin, scheme, authority)) {
    return false;
  }
  if (scheme != "https" || authority.empty()) {
    return false;
  }
  if (authority.find_first_of("@:") != std::string_view::npos) {
    return false;
  }
  return equals_ignore_case_ascii(authority, policy.allowed_host);
}

bool is_permission_allowed(const security_policy& policy,
                           const std::string& permission_kind) {
  // v1 denies ALL permissions, always (§7 rule 4). Both parameters are
  // intentionally unused.
  (void)policy;
  (void)permission_kind;
  return false;
}

std::optional<runtime_version> parse_runtime_version(
    std::string_view text) {
  // The channel suffix (" beta" / " dev" / " canary") is ignored:
  // only the version part before the first space is parsed.
  const std::string_view numeric = text.substr(0, text.find(' '));
  if (numeric.empty()) {
    return std::nullopt;
  }
  runtime_version version;
  std::uint32_t* components[4] = {&version.major, &version.minor,
                                  &version.build, &version.patch};
  std::size_t count = 0;
  std::size_t start = 0;
  while (true) {
    if (count >= 4) {
      return std::nullopt;  // more than four components
    }
    const std::size_t dot = numeric.find('.', start);
    const std::string_view part =
        numeric.substr(start, dot == std::string_view::npos
                                  ? std::string_view::npos
                                  : dot - start);
    if (part.empty()) {
      return std::nullopt;
    }
    std::uint64_t value = 0;
    for (const char c : part) {
      if (c < '0' || c > '9') {
        return std::nullopt;
      }
      value = value * 10 + static_cast<std::uint64_t>(c - '0');
      if (value > 0xFFFF'FFFFULL) {
        return std::nullopt;  // component overflows uint32_t
      }
    }
    *components[count] = static_cast<std::uint32_t>(value);
    ++count;
    if (dot == std::string_view::npos) {
      break;
    }
    start = dot + 1;
    if (start >= numeric.size()) {
      return std::nullopt;  // trailing dot: empty final component
    }
  }
  return version;
}

bool runtime_version_at_least(const runtime_version& version,
                              const runtime_version& minimum) {
  if (version.major != minimum.major) {
    return version.major > minimum.major;
  }
  if (version.minor != minimum.minor) {
    return version.minor > minimum.minor;
  }
  if (version.build != minimum.build) {
    return version.build > minimum.build;
  }
  return version.patch >= minimum.patch;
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
