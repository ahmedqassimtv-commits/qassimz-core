// qcore::error — a plain, copyable error value (Phase 2 foundation slice).
#pragma once

#include <string>

namespace qcore {

// An error value: a machine-readable code plus a human-readable message and
// the subsystem that produced it. No exceptions, no error-code enum
// sprawl: callers compare `code` against qcore::errors::*.
struct error {
  int code = 0;
  std::string message;
  std::string category;

  // "[category:code] message", e.g. "[config:1] config key not found: 'x'".
  std::string to_string() const;

  bool operator==(const error& other) const = default;
};

namespace errors {

// Well-known error codes. Libraries may use their own codes, but these
// cover the common cases (missing key, bad value, unreadable file, ...).
inline constexpr int kOk = 0;
inline constexpr int kNotFound = 1;
inline constexpr int kInvalidArgument = 2;
inline constexpr int kIoError = 3;
inline constexpr int kUnsupported = 4;
inline constexpr int kInternal = 5;

}  // namespace errors

error make_error(int code, std::string message, std::string category);

}  // namespace qcore
