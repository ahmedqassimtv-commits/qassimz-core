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
inline constexpr int kSecurityCryptoFailed = 2010;
inline constexpr int kSecurityDpapiFailed = 2011;
inline constexpr int kSecurityEnvelopeInvalid = 2012;
inline constexpr int kSecurityCredentialFailed = 2013;
inline constexpr int kSecuritySignatureInvalid = 2014;
inline constexpr int kSecurityRollbackRejected = 2015;
inline constexpr int kSecurityAuthenticodeInvalid = 2016;
inline constexpr int kSecurityThumbprintMismatch = 2017;
inline constexpr int kSecurityRevocationStale = 2018;
inline constexpr int kSecurityKeyRevoked = 2019;
// Order 52: the worker file's SHA-256 does not match the pinned
// digest and no approved Authenticode signature vouched for it.
inline constexpr int kSecurityWorkerIntegrityMismatch = 2020;

}  // namespace qcore::security::errors
