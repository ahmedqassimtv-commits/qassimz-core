// engine/qcore-host/src/detail/utf8.hpp — the SINGLE UTF-8 <-> UTF-16
// conversion point for the host (Phase 3, Step 3 hardening, Wave 3 item 5).
//
// DESIGN (Wave 3 decision — read before touching this file):
//
//   * The conversion core is a PORTABLE, hand-written, strict UTF-8 codec
//     (no Win32 API calls anywhere in this file, no <windows.h> — the
//     file must stay includable from the headless Linux tests). The SAME
//     code path serves production on Windows and the tests on Linux:
//     there is no Win32 branch and no test-only branch.
//   * The codec decodes to Unicode scalar values (char32_t) first and
//     encodes from there, so validation is shared by every direction:
//       - UTF-8 decoding rejects stray continuation bytes, truncated
//         sequences, overlong encodings, UTF-8-encoded surrogates
//         (U+D800-U+DFFF), and code points above U+10FFFF.
//       - UTF-16 decoding rejects lone high/low surrogates.
//     A failure is a qcore::error (kInvalidArgument, category "host.utf8"),
//     never a silent empty string and never a lossy '?' substitution.
//   * The wide side is wchar_t-width aware (if constexpr on
//     sizeof(wchar_t)): on Windows wchar_t is 16-bit, so the wide form IS
//     UTF-16 (surrogate pairs, via the same encode/decode helpers the
//     char16_t API below uses); on Linux wchar_t is 32-bit, so the wide
//     form holds scalar values directly. The char16_t API
//     (utf8_to_utf16 / utf16_to_utf8) is the platform-independent form of
//     the UTF-16 logic: it is what the Windows production path is made of
//     (utf8_to_wide on Windows is decode -> UTF-16 -> bitwise copy), and
//     it is fully exercised by the headless tests on Linux, where
//     wchar_t is 32-bit and the 16-bit branch cannot run.
//   * Filesystem paths go through the same codec: utf8_to_path validates
//     the UTF-8 and then builds the path from UTF-8 bytes (the
//     std::u8string constructor, defined to interpret its input as UTF-8
//     on every platform — MSVC converts to UTF-16, libstdc++ keeps the
//     bytes). path_to_utf8 is wide_to_utf8(path.wstring()) on Windows
//     (strict UTF-16 validation) and path.u8string() elsewhere (the POSIX
//     native encoding is UTF-8 by definition). Call sites must NEVER use
//     the path narrow-string accessor for a log/error string on Windows:
//     it returns the ANSI code-page form and silently mangles non-ASCII
//     names.
//   * Empty input is valid and converts to empty output in every
//     direction; it is not an error.
//
// What this replaced (Wave 3): three ad-hoc local UTF-8-to-wide helpers
// (window.cpp title-only, host.cpp app_id-only, webview.cpp) plus a local
// wide-to-UTF-8 in webview.cpp — all calling the Win32 conversion APIs
// directly and all failing SILENTLY (empty string on invalid input). Every call site now uses this helper and handles the
// error: a bad title falls back to "Host" (window creation must never
// fail on a title), a bad app_id fails host startup loudly, a bad message
// / URL / allowed_host fails that call with err() instead of posting or
// navigating an empty string.
//
// This header is header-only (inline functions) so the headless tests can
// include it without linking the Windows-only sources. It is covered by
// the header-isolation rule in the other direction: it must never include
// a Windows/WebView2 header (it includes only the C++ standard library
// plus qcore/error.hpp + qcore/result.hpp).
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/result.hpp"

namespace qcore::host::detail {

// Error category for every conversion failure from this file.
inline constexpr std::string_view kUtf8Category = "host.utf8";

namespace utf8_detail {

// Builds the error every converter below returns on invalid input.
inline qcore::error utf8_error(const std::string& message) {
  return qcore::make_error(qcore::errors::kInvalidArgument, message,
                           std::string(kUtf8Category));
}

// Strict UTF-8 -> scalar values. Rejects: stray continuation bytes,
// truncated sequences, overlong encodings (C0/C1 leads and short forms),
// UTF-8-encoded surrogates, and code points above U+10FFFF. The lead
// byte ranges already exclude the overlong 2-byte forms (C2 is the
// lowest valid 2-byte lead); the explicit range checks below catch the
// 3- and 4-byte overlong forms.
inline qcore::result<std::vector<char32_t>> decode_utf8(
    std::string_view text) {
  std::vector<char32_t> out;
  out.reserve(text.size());
  std::size_t i = 0;
  while (i < text.size()) {
    const auto first = static_cast<unsigned char>(text[i]);
    char32_t code_point = 0;
    std::size_t extra = 0;
    if (first <= 0x7F) {
      code_point = first;
      extra = 0;
    } else if (first >= 0xC2 && first <= 0xDF) {
      code_point = static_cast<char32_t>(first & 0x1F);
      extra = 1;
    } else if (first >= 0xE0 && first <= 0xEF) {
      code_point = static_cast<char32_t>(first & 0x0F);
      extra = 2;
    } else if (first >= 0xF0 && first <= 0xF4) {
      code_point = static_cast<char32_t>(first & 0x07);
      extra = 3;
    } else {
      return qcore::result<std::vector<char32_t>>::err(utf8_error(
          "invalid UTF-8 lead byte at offset " + std::to_string(i)));
    }
    if (i + extra >= text.size()) {
      return qcore::result<std::vector<char32_t>>::err(utf8_error(
          "truncated UTF-8 sequence at offset " + std::to_string(i)));
    }
    for (std::size_t k = 1; k <= extra; ++k) {
      const auto cont = static_cast<unsigned char>(text[i + k]);
      if ((cont & 0xC0) != 0x80) {
        return qcore::result<std::vector<char32_t>>::err(utf8_error(
            "invalid UTF-8 continuation byte at offset " +
            std::to_string(i + k)));
      }
      code_point =
          static_cast<char32_t>((code_point << 6) | (cont & 0x3F));
    }
    if (extra == 2) {
      if (code_point < 0x800) {
        return qcore::result<std::vector<char32_t>>::err(
            utf8_error("overlong UTF-8 sequence at offset " +
                       std::to_string(i)));
      }
      if (code_point >= 0xD800 && code_point <= 0xDFFF) {
        return qcore::result<std::vector<char32_t>>::err(utf8_error(
            "UTF-8-encoded surrogate at offset " + std::to_string(i)));
      }
    }
    if (extra == 3) {
      if (code_point < 0x10000) {
        return qcore::result<std::vector<char32_t>>::err(
            utf8_error("overlong UTF-8 sequence at offset " +
                       std::to_string(i)));
      }
      if (code_point > 0x10FFFF) {
        return qcore::result<std::vector<char32_t>>::err(utf8_error(
            "UTF-8 code point above U+10FFFF at offset " +
            std::to_string(i)));
      }
    }
    out.push_back(code_point);
    i += extra + 1;
  }
  return qcore::result<std::vector<char32_t>>::ok(std::move(out));
}

// Scalar values -> UTF-8. Infallible for validated scalar values (every
// caller decodes first, so the input is already known-valid).
// Same idiom as the JSON string encoder in bridge.cpp (unsigned
// constants, proven clean under the project's clang-tidy gate).
inline void append_utf8(std::string& out, char32_t code_point) {
  if (code_point < 0x80U) {
    out.push_back(static_cast<char>(code_point));
  } else if (code_point < 0x800U) {
    out.push_back(static_cast<char>(0xC0U | (code_point >> 6U)));
    out.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
  } else if (code_point < 0x10000U) {
    out.push_back(static_cast<char>(0xE0U | (code_point >> 12U)));
    out.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
  } else {
    out.push_back(static_cast<char>(0xF0U | (code_point >> 18U)));
    out.push_back(static_cast<char>(0x80U | ((code_point >> 12U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | ((code_point >> 6U) & 0x3FU)));
    out.push_back(static_cast<char>(0x80U | (code_point & 0x3FU)));
  }
}

// Strict UTF-16 -> scalar values. Rejects lone high surrogates (including
// a high surrogate at the end) and lone low surrogates.
inline qcore::result<std::vector<char32_t>> decode_utf16(
    std::u16string_view text) {
  std::vector<char32_t> out;
  out.reserve(text.size());
  std::size_t i = 0;
  while (i < text.size()) {
    const char32_t unit = text[i];
    if (unit >= 0xD800 && unit <= 0xDBFF) {
      if (i + 1 >= text.size()) {
        return qcore::result<std::vector<char32_t>>::err(utf8_error(
            "lone high surrogate at the end of a UTF-16 string"));
      }
      const char32_t low = text[i + 1];
      if (low < 0xDC00 || low > 0xDFFF) {
        return qcore::result<std::vector<char32_t>>::err(utf8_error(
            "high surrogate not followed by a low surrogate at offset " +
            std::to_string(i)));
      }
      out.push_back(static_cast<char32_t>(
          0x10000 + ((unit - 0xD800) << 10) + (low - 0xDC00)));
      i += 2;
    } else if (unit >= 0xDC00 && unit <= 0xDFFF) {
      return qcore::result<std::vector<char32_t>>::err(utf8_error(
          "lone low surrogate at offset " + std::to_string(i)));
    } else {
      out.push_back(unit);
      i += 1;
    }
  }
  return qcore::result<std::vector<char32_t>>::ok(std::move(out));
}

// Scalar values -> UTF-16 (surrogate pairs above the BMP). Infallible for
// validated scalar values.
inline void append_utf16(std::u16string& out, char32_t code_point) {
  if (code_point <= 0xFFFF) {
    out.push_back(static_cast<char16_t>(code_point));
  } else {
    const char32_t value = code_point - 0x10000;
    out.push_back(static_cast<char16_t>(0xD800 + (value >> 10)));
    out.push_back(static_cast<char16_t>(0xDC00 + (value & 0x3FF)));
  }
}

// Wide string -> scalar values, wchar_t-width aware (see the file header).
// On Windows (wchar_t 16-bit) the units are UTF-16 and go through the
// shared UTF-16 decoder (surrogate validation included). Elsewhere
// (wchar_t 32-bit) each unit is a scalar value and is range-checked.
inline qcore::result<std::vector<char32_t>> decode_wide(
    std::wstring_view text) {
  if constexpr (sizeof(wchar_t) == 2) {
    std::u16string units;
    units.resize(text.size());
    if (!text.empty()) {
      std::memcpy(units.data(), text.data(),
                  text.size() * sizeof(wchar_t));
    }
    return decode_utf16(units);
  } else {
    std::vector<char32_t> out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
      const char32_t code_point = static_cast<char32_t>(text[i]);
      if (code_point > 0x10FFFF ||
          (code_point >= 0xD800 && code_point <= 0xDFFF)) {
        return qcore::result<std::vector<char32_t>>::err(utf8_error(
            "invalid wide character at offset " + std::to_string(i)));
      }
      out.push_back(code_point);
    }
    return qcore::result<std::vector<char32_t>>::ok(std::move(out));
  }
}

// Scalar values -> wide string, wchar_t-width aware (see the file header).
// On Windows (wchar_t 16-bit) this is the UTF-16 encoding, copied
// bitwise into the wstring; elsewhere each scalar value is one unit.
inline std::wstring encode_wide(const std::vector<char32_t>& code_points) {
  std::wstring out;
  if constexpr (sizeof(wchar_t) == 2) {
    std::u16string units;
    for (const char32_t code_point : code_points) {
      append_utf16(units, code_point);
    }
    out.resize(units.size());
    if (!units.empty()) {
      std::memcpy(out.data(), units.data(),
                  units.size() * sizeof(wchar_t));
    }
  } else {
    out.reserve(code_points.size());
    for (const char32_t code_point : code_points) {
      out.push_back(static_cast<wchar_t>(code_point));
    }
  }
  return out;
}

}  // namespace utf8_detail

// UTF-8 -> UTF-16. The platform-independent form of the UTF-16 logic:
// on Windows this is exactly what utf8_to_wide is made of, and the
// headless tests exercise the surrogate-pair path through this function
// (on Linux wchar_t is 32-bit, so the 16-bit branch of utf8_to_wide
// cannot run there — this function is how that logic is still tested).
inline qcore::result<std::u16string> utf8_to_utf16(std::string_view text) {
  qcore::result<std::vector<char32_t>> decoded = utf8_detail::decode_utf8(text);
  if (!decoded.has_value()) {
    return qcore::result<std::u16string>::err(decoded.error());
  }
  std::u16string out;
  for (const char32_t code_point : decoded.value()) {
    utf8_detail::append_utf16(out, code_point);
  }
  return qcore::result<std::u16string>::ok(std::move(out));
}

// UTF-16 -> UTF-8. The platform-independent form of the wide decode:
// the same surrogate validation the Windows wide_to_utf8 runs.
inline qcore::result<std::string> utf16_to_utf8(std::u16string_view text) {
  qcore::result<std::vector<char32_t>> decoded =
      utf8_detail::decode_utf16(text);
  if (!decoded.has_value()) {
    return qcore::result<std::string>::err(decoded.error());
  }
  std::string out;
  for (const char32_t code_point : decoded.value()) {
    utf8_detail::append_utf8(out, code_point);
  }
  return qcore::result<std::string>::ok(std::move(out));
}

// UTF-8 -> native wide string (UTF-16 on Windows, UTF-32 wchar_t on
// Linux). This is the function Win32 call sites use: CreateWindowExW,
// SetCurrentProcessExplicitAppUserModelID, PostWebMessageAsJson,
// Navigate, SetVirtualHostNameToFolderMapping. Returns err() on invalid
// UTF-8 — callers decide the fallback (title: default title; app_id:
// fail startup; message/URL/host: fail the call).
inline qcore::result<std::wstring> utf8_to_wide(std::string_view text) {
  qcore::result<std::vector<char32_t>> decoded = utf8_detail::decode_utf8(text);
  if (!decoded.has_value()) {
    return qcore::result<std::wstring>::err(decoded.error());
  }
  return qcore::result<std::wstring>::ok(
      utf8_detail::encode_wide(decoded.value()));
}

// Native wide string -> UTF-8. This is the function COM strings come
// home through: GetAvailableCoreWebView2BrowserVersionString,
// NavigationStarting URIs, WebMessage sources and payloads. Returns
// err() on invalid UTF-16 (lone surrogates) — callers drop the value
// (with a warning log) instead of forwarding a mangled string.
inline qcore::result<std::string> wide_to_utf8(std::wstring_view text) {
  qcore::result<std::vector<char32_t>> decoded = utf8_detail::decode_wide(text);
  if (!decoded.has_value()) {
    return qcore::result<std::string>::err(decoded.error());
  }
  std::string out;
  for (const char32_t code_point : decoded.value()) {
    utf8_detail::append_utf8(out, code_point);
  }
  return qcore::result<std::string>::ok(std::move(out));
}

// UTF-8 -> filesystem path. Validates the UTF-8 through the shared codec
// and then builds the path from UTF-8 bytes (the std::u8string
// constructor is defined to interpret its input as UTF-8 on every
// platform). Never build a path from a UTF-8 std::string directly:
// path(std::string) interprets narrow strings in the native (ANSI on
// Windows) encoding and mangles non-ASCII names.
inline qcore::result<std::filesystem::path> utf8_to_path(
    std::string_view text) {
  if (text.empty()) {
    return qcore::result<std::filesystem::path>::ok(
        std::filesystem::path{});
  }
  qcore::result<std::vector<char32_t>> decoded = utf8_detail::decode_utf8(text);
  if (!decoded.has_value()) {
    return qcore::result<std::filesystem::path>::err(decoded.error());
  }
  const std::u8string bytes(
      reinterpret_cast<const char8_t*>(text.data()), text.size());
  return qcore::result<std::filesystem::path>::ok(
      std::filesystem::path(bytes));
}

// Filesystem path -> UTF-8 (for log lines and error messages — the logger
// is UTF-8). On Windows this validates the UTF-16 form strictly; on
// POSIX the native encoding is UTF-8 and u8string() is UTF-8 by
// definition. Never use the path narrow-string accessor for this on
// Windows: it returns the ANSI code-page form and silently mangles
// non-ASCII names.
inline qcore::result<std::string> path_to_utf8(
    const std::filesystem::path& path) {
#ifdef _WIN32
  return wide_to_utf8(path.wstring());
#else
  // POSIX native encoding is UTF-8; u8string() is UTF-8 by definition.
  // (C++20: u8string() returns std::u8string, so the bytes are copied
  // into a std::string explicitly — char8_t and char share the layout.)
  const std::u8string bytes = path.u8string();
  return qcore::result<std::string>::ok(std::string(
      reinterpret_cast<const char*>(bytes.data()), bytes.size()));
#endif
}

}  // namespace qcore::host::detail
