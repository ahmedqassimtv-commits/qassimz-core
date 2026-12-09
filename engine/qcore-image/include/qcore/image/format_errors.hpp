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
// A container or document that ends before its own structure is complete: a
// ZIP without its end-of-central-directory record, a PDF without its
// end-of-file marker, an SVG whose element tree never closes. Distinct from
// kBadFormat, which stays the code for bytes that are wrong rather than
// missing, so a caller can tell "cut short" from "malformed" without reading
// the message text.
inline constexpr int kTruncatedDocument = 6008;

}  // namespace qcore::image::errors
