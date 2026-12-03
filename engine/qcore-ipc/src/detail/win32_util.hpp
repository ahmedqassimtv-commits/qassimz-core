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

#include "qcore/error.hpp"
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

}  // namespace qcore::ipc::detail
