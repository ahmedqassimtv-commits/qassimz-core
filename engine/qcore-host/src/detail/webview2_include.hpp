// engine/qcore-host/src/detail/webview2_include.hpp — the SINGLE
// SDK-include point for the host (Phase 3, Step 3).
//
// Isolation rule (plan §2.1): this is the ONLY place that includes
// <windows.h>, <WebView2.h>, <wil/...>, or any other Windows/WebView2
// SDK header. NO other file may include those headers directly — public
// headers (engine/qcore-host/include/qcore/host/*) never include them,
// and .cpp files include this wrapper instead (e.g. window.cpp,
// webview.cpp). The wrapper sets NOMINMAX and WIN32_LEAN_AND_MEAN
// before <windows.h> so the min/max macros never break std::min/std::max
// (Phase 2, run #7). The #ifndef guards match the repo pattern: CMake
// also defines both macros for every target, so an unguarded #define
// would raise C4005.
//
// Included headers, in order:
//   <windows.h>  Win32 (window, messages, DPI, fullscreen, DWM)
//   <objbase.h>  COM base interfaces and initialization APIs
//   <WebView2.h> WebView2 SDK (adapter only; never in a public header)
//   <wil/com.h>  WIL RAII COM pointers (wil::com_ptr) — throwing helpers
//                are NEVER used; HRESULTs become qcore::error (§2.2)
//   <wrl.h>      WRL Callback helpers for COM event handlers
//   <dwmapi.h>   DWMWA_USE_IMMERSIVE_DARK_MODE (dark title bar)
//   <shlobj.h>   SHGetKnownFolderPath (user-data folder resolution)
#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>

#include <objbase.h>
#include <WebView2.h>
#include <wil/com.h>
#include <wrl.h>

#include <dwmapi.h>
#include <shlobj.h>
