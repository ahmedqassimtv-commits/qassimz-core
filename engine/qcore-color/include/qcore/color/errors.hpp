// qcore::color::errors — error codes for preset schema, linear-light
// effect evaluation, and still-image output encoding (ORDER 64).
#pragma once

#include <string>

#include "qcore/error.hpp"

namespace qcore::color::errors {

inline constexpr const char* kCategory = "qcore.color";

inline constexpr int kUnknownEffect = 7001;
inline constexpr int kParameterOutOfRange = 7002;
inline constexpr int kMissingField = 7003;
inline constexpr int kUnsupportedSchemaVersion = 7004;
inline constexpr int kUnsupportedOutputFormat = 7005;
inline constexpr int kInvalidPreset = 7006;
inline constexpr int kInvalidImage = 7007;
inline constexpr int kEncodeFailed = 7008;
inline constexpr int kDecodeFailed = 7009;
inline constexpr int kInternal = 7010;

[[nodiscard]] inline qcore::error make_error(int code, std::string message) {
  return qcore::make_error(code, std::move(message), kCategory);
}

}  // namespace qcore::color::errors
