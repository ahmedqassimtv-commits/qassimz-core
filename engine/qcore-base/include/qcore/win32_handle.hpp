// qcore::win32_handle — Windows HANDLE specialization of qcore::unique_resource
// (A-24: split out of qcore/resource.hpp so resource.hpp stays free of
// <windows.h> and purely portable C++20).
#pragma once

#include "qcore/resource.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace qcore {

// Deleter for Windows handles: closes with CloseHandle, never throws.
struct handle_deleter {
  void operator()(HANDLE handle) const noexcept {
    if ((handle != nullptr) && (handle != INVALID_HANDLE_VALUE)) {
      static_cast<void>(::CloseHandle(handle));
    }
  }
};

template <>
struct resource_empty<HANDLE> {
  static HANDLE value() noexcept { return INVALID_HANDLE_VALUE; }
};

// HANDLE is empty for BOTH NULL and INVALID_HANDLE_VALUE: many Win32
// APIs return NULL on failure (CreateEventW, CreateJobObjectW) while
// others return INVALID_HANDLE_VALUE (CreateFileW). Both spellings are
// accepted as empty input and both read as !handle; the stored empty
// value is always INVALID_HANDLE_VALUE (resource_empty<HANDLE> above),
// so get() on an empty handle returns INVALID_HANDLE_VALUE — test
// emptiness with operator bool, never get() == nullptr.
template <>
struct resource_is_empty<HANDLE> {
  static bool check(HANDLE value) noexcept {
    return value == nullptr || value == INVALID_HANDLE_VALUE;
  }
};

// RAII owner of a Windows HANDLE. Empty input: NULL or
// INVALID_HANDLE_VALUE (both read as !handle); stored empty value:
// INVALID_HANDLE_VALUE (see resource_is_empty<HANDLE> above).
using unique_handle = unique_resource<HANDLE, handle_deleter>;

}  // namespace qcore

#endif  // _WIN32
