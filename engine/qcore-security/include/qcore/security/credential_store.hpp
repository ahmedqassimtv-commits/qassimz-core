// qcore::security::credential_store — Windows Credential Manager generic
// credential storage under the "QASSIMZ/<purpose>" namespace (Phase 05 PR 2).
//
// Pure C++20 public header: no <windows.h>, no <wincred.h>.
#pragma once

#include <cstddef>
#include <string>
#include <string_view>

#include "qcore/result.hpp"
#include "qcore/security/secret_buffer.hpp"

namespace qcore::security {

// Windows CRED_MAX_CREDENTIAL_BLOB_SIZE (512 bytes for CRED_TYPE_GENERIC).
inline constexpr std::size_t kMaxCredentialSecretBytes = 512;

// Validates `purpose` (UTF-8, non-empty, <= 128 bytes, no NUL/control chars,
// no backslash, no "..") and returns "QASSIMZ/<purpose>".
qcore::result<std::string> build_credential_target_name(
    std::string_view purpose);

// Stores `secret` under CRED_TYPE_GENERIC / CRED_PERSIST_LOCAL_MACHINE with
// target "QASSIMZ/<purpose>". Arabic UTF-8 purposes are supported via Wide API.
qcore::result<void> credential_store(std::string_view purpose,
                                     const secret_buffer& secret);

// Loads "QASSIMZ/<purpose>" into a heap-backed secret_buffer. The OS
// CredentialBlob is wiped with SecureZeroMemory before CredFree. Returns
// kNotFound if absent.
qcore::result<secret_buffer> credential_load(std::string_view purpose);

// Erases "QASSIMZ/<purpose>". Returns kNotFound if absent.
qcore::result<void> credential_erase(std::string_view purpose);

}  // namespace qcore::security
