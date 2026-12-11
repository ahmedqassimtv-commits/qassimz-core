// qcore::media::errors — error codes and category for qcore-media.
#pragma once

#include "qcore/error.hpp"

namespace qcore::media::errors {

inline constexpr const char* kCategory = "qcore.media";

inline constexpr int kInvalidArgument = qcore::errors::kInvalidArgument;
inline constexpr int kUnsupported = qcore::errors::kUnsupported;

// Named layout and pixel-format error codes (block 14001-14099).
inline constexpr int kInvalidDimensions = 14001;
inline constexpr int kOddDimensionsNotAllowed = 14002;
inline constexpr int kStrideTooSmall = 14003;
inline constexpr int kStrideMisaligned = 14004;
inline constexpr int kBufferTooSmall = 14005;
inline constexpr int kUnsupportedPixelFormat = 14006;
inline constexpr int kDimensionMismatch = 14007;

}  // namespace qcore::media::errors
