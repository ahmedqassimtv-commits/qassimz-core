// Shared Win32 helpers for the qcore-ipc Windows transport
// (Phase 4, Step 2). Header-only, Windows-only: included ONLY by
// Win32 TUs (transport_win32.cpp, process_win32.cpp, the demo worker
// main.cpp). Never include from a public header or a Linux TU.
// NOMINMAX + WIN32_LEAN_AND_MEAN come from qassimz_configure_target.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include <windows.h>

#include <Aclapi.h>
#include <sddl.h>

#include "qcore/error.hpp"
#include "qcore/ipc/protocol.hpp"
#include "qcore/result.hpp"

namespace qcore::ipc::detail {

// Strict UTF-8 -> UTF-16 conversion (CP_UTF8, MB_ERR_INVALID_CHARS:
// no lossy fallback). Used for pipe names, exe paths, command lines
// and environment values, so Arabic paths round-trip exactly.
inline qcore::result<std::wstring> utf8_to_wide(std::string_view text) {
  if (text.empty()) {
    return qcore::result<std::wstring>::ok(std::wstring{});
  }
  if (text.size() >
      static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    return qcore::result<std::wstring>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "text too long", "qcore.ipc"));
  }
  const int needed = ::MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
      static_cast<int>(text.size()), nullptr, 0);
  if (needed <= 0) {
    return qcore::result<std::wstring>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "invalid UTF-8", "qcore.ipc"));
  }
  std::wstring wide(static_cast<std::size_t>(needed), L'\0');
  const int written = ::MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, text.data(),
      static_cast<int>(text.size()), wide.data(), needed);
  if (written != needed) {
    return qcore::result<std::wstring>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "invalid UTF-8", "qcore.ipc"));
  }
  return qcore::result<std::wstring>::ok(std::move(wide));
}

// Strict UTF-16 -> UTF-8 conversion (CP_UTF8, WC_ERR_INVALID_CHARS:
// no lossy fallback). Used for reading environment values back.
inline qcore::result<std::string> wide_to_utf8(std::wstring_view text) {
  if (text.empty()) {
    return qcore::result<std::string>::ok(std::string{});
  }
  if (text.size() >
      static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    return qcore::result<std::string>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "text too long", "qcore.ipc"));
  }
  const int needed = ::WideCharToMultiByte(
      CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
      static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
  if (needed <= 0) {
    return qcore::result<std::string>::err(qcore::make_error(
        qcore::errors::kInternal,
        "WideCharToMultiByte failed (win32=" +
            std::to_string(::GetLastError()) + ")",
        "qcore.ipc"));
  }
  std::string out(static_cast<std::size_t>(needed), '\0');
  const int written = ::WideCharToMultiByte(
      CP_UTF8, WC_ERR_INVALID_CHARS, text.data(),
      static_cast<int>(text.size()), out.data(), needed, nullptr, nullptr);
  if (written != needed) {
    return qcore::result<std::string>::err(qcore::make_error(
        qcore::errors::kInternal,
        "WideCharToMultiByte failed (win32=" +
            std::to_string(::GetLastError()) + ")",
        "qcore.ipc"));
  }
  return qcore::result<std::string>::ok(std::move(out));
}

// Lowercase hex encode (2 chars per byte). Used for the session token
// in the worker's environment (QASSIMZ_IPC_TOKEN): printable, no NULs.
inline std::string hex_encode(const std::uint8_t* data, std::size_t size) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(size * 2U);
  for (std::size_t i = 0; i < size; ++i) {
    out.push_back(kHex[data[i] >> 4U]);
    out.push_back(kHex[data[i] & 0x0FU]);
  }
  return out;
}

// Strict hex decode: even length, hex chars only (either case).
inline qcore::result<std::vector<std::uint8_t>> hex_decode(
    std::string_view text) {
  auto hex_value = [](char c) -> int {
    if (c >= '0' && c <= '9') {
      return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
      return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
      return c - 'A' + 10;
    }
    return -1;
  };
  if (text.size() % 2U != 0U) {
    return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "odd hex length", "qcore.ipc"));
  }
  std::vector<std::uint8_t> bytes;
  bytes.reserve(text.size() / 2U);
  for (std::size_t i = 0; i < text.size(); i += 2U) {
    const int hi = hex_value(text[i]);
    const int lo = hex_value(text[i + 1U]);
    if (hi < 0 || lo < 0) {
      return qcore::result<std::vector<std::uint8_t>>::err(
          qcore::make_error(qcore::errors::kInvalidArgument,
                            "non-hex character", "qcore.ipc"));
    }
    bytes.push_back(
        static_cast<std::uint8_t>((hi << 4) | lo));
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(bytes));
}

// Clamps a chrono timeout to a DWORD wait value (0 = return at once).
inline DWORD to_wait_ms(std::chrono::milliseconds timeout) noexcept {
  if (timeout.count() <= 0) {
    return 0;
  }
  if (timeout.count() >= static_cast<std::int64_t>(INFINITE)) {
    return INFINITE - 1U;
  }
  return static_cast<DWORD>(timeout.count());
}

// IPC-04: short backoff between client connect retries when the
// pipe does not exist yet (WaitNamedPipeW returns at once with
// ERROR_FILE_NOT_FOUND, so an unpaused loop busy-spins). Doubles
// from 25 ms, capped at 200 ms.
inline std::chrono::milliseconds client_not_found_backoff(
    std::uint32_t attempt) noexcept {
  const std::uint32_t shift = attempt < 3U ? attempt : 3U;
  return std::chrono::milliseconds(25LL << shift);
}

// IPC-08: client CreateFileW flags. SECURITY_SQOS_PRESENT +
// SECURITY_IDENTIFICATION: the server may identify this client
// (PID/SID checks) but cannot impersonate it for resource access.
inline DWORD client_create_file_flags() noexcept {
  return FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT |
         SECURITY_IDENTIFICATION;
}

// IPC-14: THE current-user-only DACL builder for qcore-ipc (one
// implementation, shared by every pipe creation path). Owns a
// SECURITY_ATTRIBUTES whose DACL grants GENERIC_ALL to the current
// user SID only; valid while the object lives (CreateNamedPipeW
// copies the DACL at creation).
struct user_only_security {
  HANDLE token = nullptr;
  std::vector<std::uint8_t> sid_storage;
  PACL acl = nullptr;
  SECURITY_DESCRIPTOR descriptor{};
  SECURITY_ATTRIBUTES attributes{};
  user_only_security() {
    attributes.nLength = sizeof(attributes);
    attributes.lpSecurityDescriptor = &descriptor;
    attributes.bInheritHandle = FALSE;
  }
  ~user_only_security() {
    if (acl != nullptr) {
      ::LocalFree(acl);
      acl = nullptr;
    }
    if (token != nullptr) {
      ::CloseHandle(token);
      token = nullptr;
    }
  }
  user_only_security(const user_only_security&) = delete;
  user_only_security& operator=(const user_only_security&) = delete;
  user_only_security(user_only_security&&) = delete;
  user_only_security& operator=(user_only_security&&) = delete;
};

// REG-264: `extra_sid_text` names one additional trustee - the AppContainer
// the worker runs inside - granted GENERIC_ALL beside the current user. Empty
// keeps the historical one-trustee DACL. GENERIC_ALL rather than read+write
// because that is the shape REG-263 measured working; a narrower grant would
// be an unmeasured change to a measured result.
inline qcore::result<void> build_user_only_security(
    user_only_security& out, const std::string& extra_sid_text = std::string()) {
  const auto fail = [](const char* what, DWORD code) {
    return qcore::result<void>::err(qcore::make_error(
        errors::kIpcTransportError,
        std::string(what) + " (win32=" + std::to_string(code) + ")",
        "qcore.ipc"));
  };
  HANDLE raw_token = nullptr;
  if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &raw_token) ==
      FALSE) {
    return fail("OpenProcessToken failed", ::GetLastError());
  }
  out.token = raw_token;
  DWORD size = 0;
  ::GetTokenInformation(out.token, TokenUser, nullptr, 0, &size);
  if (::GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
    return fail("GetTokenInformation size query failed", ::GetLastError());
  }
  std::vector<std::uint8_t> buffer(size);
  if (::GetTokenInformation(out.token, TokenUser, buffer.data(), size,
                            &size) == FALSE) {
    return fail("GetTokenInformation failed", ::GetLastError());
  }
  const TOKEN_USER* user =
      reinterpret_cast<const TOKEN_USER*>(buffer.data());
  if (user->User.Sid == nullptr || ::IsValidSid(user->User.Sid) == FALSE) {
    return fail("current user SID is invalid", ::GetLastError());
  }
  const DWORD sid_length = ::GetLengthSid(user->User.Sid);
  out.sid_storage.resize(sid_length);
  if (::CopySid(sid_length, out.sid_storage.data(), user->User.Sid) ==
      FALSE) {
    return fail("CopySid failed", ::GetLastError());
  }
  std::vector<EXPLICIT_ACCESSW> entries(1);
  entries[0].grfAccessPermissions = GENERIC_ALL;
  entries[0].grfAccessMode = SET_ACCESS;
  entries[0].grfInheritance = NO_INHERITANCE;
  entries[0].Trustee.TrusteeForm = TRUSTEE_IS_SID;
  entries[0].Trustee.TrusteeType = TRUSTEE_IS_USER;
  entries[0].Trustee.ptstrName =
      reinterpret_cast<LPWSTR>(out.sid_storage.data());
  PSID extra_sid = nullptr;
  if (!extra_sid_text.empty()) {
    auto extra_wide = utf8_to_wide(extra_sid_text);
    if (!extra_wide.has_value()) {
      return fail("app container SID is not valid UTF-8", 0);
    }
    if (::ConvertStringSidToSidW(extra_wide.value().c_str(), &extra_sid) ==
        FALSE) {
      return fail("ConvertStringSidToSid failed", ::GetLastError());
    }
    EXPLICIT_ACCESSW extra{};
    extra.grfAccessPermissions = GENERIC_ALL;
    extra.grfAccessMode = SET_ACCESS;
    extra.grfInheritance = NO_INHERITANCE;
    extra.Trustee.TrusteeForm = TRUSTEE_IS_SID;
    extra.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
    extra.Trustee.ptstrName = reinterpret_cast<LPWSTR>(extra_sid);
    entries.push_back(extra);
  }
  PACL acl = nullptr;
  const DWORD acl_result =
      ::SetEntriesInAclW(static_cast<ULONG>(entries.size()), entries.data(),
                         nullptr, &acl);
  if (extra_sid != nullptr) {
    ::LocalFree(extra_sid);
    extra_sid = nullptr;
  }
  if (acl_result != ERROR_SUCCESS) {
    return fail("SetEntriesInAcl failed", acl_result);
  }
  out.acl = acl;
  if (::InitializeSecurityDescriptor(&out.descriptor,
                                     SECURITY_DESCRIPTOR_REVISION) == FALSE) {
    return fail("InitializeSecurityDescriptor failed", ::GetLastError());
  }
  if (::SetSecurityDescriptorDacl(&out.descriptor, TRUE, out.acl, FALSE) ==
      FALSE) {
    return fail("SetSecurityDescriptorDacl failed", ::GetLastError());
  }
  return qcore::result<void>::ok();
}

// IPC-15: CommandLineToArgvW-compatible argument quoting: quote
// when the argument is empty or contains space/tab/quote; escape
// quotes with backslashes and double backslash runs before a quote
// or the closing quote.
inline std::wstring quote_windows_argument(std::wstring_view arg) {
  const bool needs_quotes =
      arg.empty() || arg.find_first_of(L" \t\"") != std::wstring_view::npos;
  if (!needs_quotes) {
    return std::wstring(arg);
  }
  std::wstring out;
  out.push_back(L'"');
  std::size_t backslashes = 0;
  for (const wchar_t ch : arg) {
    if (ch == L'\\') {
      ++backslashes;
      continue;
    }
    if (ch == L'"') {
      out.append(backslashes * 2U + 1U, L'\\');
      out.push_back(L'"');
    } else {
      out.append(backslashes, L'\\');
      out.push_back(ch);
    }
    backslashes = 0;
  }
  out.append(backslashes * 2U, L'\\');
  out.push_back(L'"');
  return out;
}

}  // namespace qcore::ipc::detail
