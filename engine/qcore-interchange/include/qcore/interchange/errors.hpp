// qcore::interchange::errors — error codes for timeline interchange and
// project readers/writers (ORDER 64 Stages 9-12).
#pragma once

#include <string>

#include "qcore/error.hpp"

namespace qcore::interchange::errors {

inline constexpr const char* kCategory = "qcore.interchange";

inline constexpr int kMalformedContainer = 8001;
inline constexpr int kCrcMismatch = 8002;
inline constexpr int kSizeMismatch = 8003;
inline constexpr int kLimitExceeded = 8004;
inline constexpr int kMalformedXml = 8005;
inline constexpr int kMalformedJson = 8006;
inline constexpr int kUnsupportedVersion = 8007;
inline constexpr int kMissingField = 8008;
inline constexpr int kInvalidTime = 8009;
inline constexpr int kInternal = 8010;

[[nodiscard]] inline qcore::error make_error(int code, std::string message) {
  return qcore::make_error(code, std::move(message), kCategory);
}

}  // namespace qcore::interchange::errors
