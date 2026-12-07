// qcore::image::errors — error codes for image document and format codecs.
#pragma once

namespace qcore::image::errors {

inline constexpr int kInvalidDocument = 6001;
inline constexpr int kBadFormat = 6002;
inline constexpr int kUnsupportedFeature = 6003;
inline constexpr int kLimitExceeded = 6004;
inline constexpr int kCompressionError = 6005;
inline constexpr int kReadOnlyDocument = 6006;
inline constexpr int kRecognisedNotRendered = 6007;

}  // namespace qcore::image::errors
