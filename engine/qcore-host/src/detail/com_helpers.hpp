// qcore::host (detail) — HRESULT -> qcore::error conversion + small
// wil::com_ptr helpers (Phase 3, Step 3).
//
// This is the ONLY place that converts HRESULTs: every COM call in
// webview.cpp funnels its failure through hresult_to_error() (or through
// query_interface() below, which calls it). WIL's throwing helpers
// (THROW_IF_FAILED, wil::check_hresult, ...) are NEVER used — the project
// convention is qcore::result everywhere, no exceptions across module
// boundaries (§2.2 of the plan).
//
// SDK types come only from detail/webview2_include.hpp (the isolation rule,
// §2.1): no <windows.h> / <WebView2.h> / <wil/...> include appears here
// directly.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/result.hpp"
#include "webview2_include.hpp"

namespace qcore::host::detail {

// Error category for every error produced here.
inline constexpr std::string_view kWebViewCategory = "host.webview";

namespace com_detail {

// Renders an HRESULT as 8 uppercase hex digits (no "0x" prefix).
inline std::string hresult_hex(HRESULT hr) {
  static constexpr char kDigits[] = "0123456789ABCDEF";
  const auto value = static_cast<std::uint32_t>(hr);
  std::string out;
  out.reserve(8);
  for (int shift = 28; shift >= 0; shift -= 4) {
    out.push_back(kDigits[(value >> shift) & 0xFu]);
  }
  return out;
}

}  // namespace com_detail

// Converts a failed HRESULT to a qcore::error. `context` names the COM call
// that failed (e.g. "CreateCoreWebView2Controller"); the message is
// "<context> (HRESULT 0xXXXXXXXX)". The code uses the existing qcore::errors
// codes where they fit, kInternal otherwise:
//   E_INVALIDARG                    -> kInvalidArgument
//   E_NOTIMPL                       -> kUnsupported
//   HRESULT_FROM_WIN32(FILE_NOT_FOUND) -> kNotFound
//   everything else                 -> kInternal
// Call only with a FAILED HRESULT (SUCCEEDED values map to kInternal with
// the same message shape, so a misuse is visible rather than silent).
inline qcore::error hresult_to_error(HRESULT hr, std::string_view context) {
  int code = qcore::errors::kInternal;
  if (hr == E_INVALIDARG) {
    code = qcore::errors::kInvalidArgument;
  } else if (hr == E_NOTIMPL) {
    code = qcore::errors::kUnsupported;
  } else if (hr == HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) {
    code = qcore::errors::kNotFound;
  }
  std::string message{context};
  message += " (HRESULT 0x";
  message += com_detail::hresult_hex(hr);
  message += ")";
  return qcore::make_error(code, std::move(message),
                           std::string(kWebViewCategory));
}

// Queries `from` for interface `To` (the Controller -> Controller2 query
// for DefaultBackgroundColor). A null source pointer is kInvalidArgument;
// a failed QueryInterface is hresult_to_error(). Uses __uuidof + put()
// (not IID_PPV_ARGS): the explicit form compiles against any wil::com_ptr
// without depending on the macro's type deduction.
template <typename To, typename From>
qcore::result<wil::com_ptr<To>> query_interface(From* from,
                                                std::string_view context) {
  if (from == nullptr) {
    return qcore::result<wil::com_ptr<To>>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        std::string(context) + " (null COM pointer)",
        std::string(kWebViewCategory)));
  }
  wil::com_ptr<To> out;
  const HRESULT hr = from->QueryInterface(
      __uuidof(To), reinterpret_cast<void**>(out.put()));
  if (FAILED(hr)) {
    return qcore::result<wil::com_ptr<To>>::err(
        hresult_to_error(hr, context));
  }
  return qcore::result<wil::com_ptr<To>>::ok(std::move(out));
}

}  // namespace qcore::host::detail
