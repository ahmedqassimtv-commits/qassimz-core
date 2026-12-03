// qcore::security::errors — security module error codes (Phase 05, block 2000-2099).
// Pure C++20 public header: no platform or vendor headers.
#pragma once

namespace qcore::security::errors {

inline constexpr int kSecurityDllHardeningFailed = 2001;
inline constexpr int kSecurityDaclFailed = 2002;
inline constexpr int kSecurityReparsePointRejected = 2003;
inline constexpr int kSecurityPathOutsideRoot = 2004;
inline constexpr int kSecurityAccessDenied = 2005;
inline constexpr int kSecurityPeerPidMismatch = 2006;
inline constexpr int kSecurityPeerTokenUnreadable = 2007;
inline constexpr int kSecurityPeerSidMismatch = 2008;
inline constexpr int kSecurityNotConfigured = 2009;

}  // namespace qcore::security::errors
