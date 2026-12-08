// qcore::interchange::errors — error codes for timeline interchange and
// project readers/writers (ORDER 64 Stages 9-12).
// Codes 5001-5010: the interchange block, outside qcore-doc's 8000-8099.
#pragma once

#include <string>

#include "qcore/error.hpp"

namespace qcore::interchange::errors {

inline constexpr const char* kCategory = "qcore.interchange";

inline constexpr int kMalformedContainer = 5001;
inline constexpr int kCrcMismatch = 5002;
inline constexpr int kSizeMismatch = 5003;
inline constexpr int kLimitExceeded = 5004;
inline constexpr int kMalformedXml = 5005;
inline constexpr int kMalformedJson = 5006;
inline constexpr int kUnsupportedVersion = 5007;
inline constexpr int kMissingField = 5008;
inline constexpr int kInvalidTime = 5009;
inline constexpr int kInternal = 5010;

[[nodiscard]] inline qcore::error make_error(int code, std::string message) {
  return qcore::make_error(code, std::move(message), kCategory);
}

}  // namespace qcore::interchange::errors
