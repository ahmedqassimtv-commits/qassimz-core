// qcore::image::errors — image module error codes (ORDER 55, block
// 4000-4099, category "qcore.image"). Pure C++20 public header: no
// platform or vendor headers. A code is allocated once and never
// renumbered (ORDER 55 rule 20); match on category and code together.
#pragma once

namespace qcore::image::errors {

// The category string every qcore::image error carries.
inline constexpr const char* kCategory = "qcore.image";

// Pixel buffer shape and conversion (4000-4001).
inline constexpr int kImageInvalidDimensions = 4000;
inline constexpr int kImageBufferSizeMismatch = 4001;

// ICC profile reading and validation (4002-4010). Each malformed-input
// class in ORDER 55 rule 37c has its own code so a support engineer can
// tell a truncated file from a lying one without opening the bytes.
inline constexpr int kImageProfileTruncated = 4002;
inline constexpr int kImageProfileBadSignature = 4003;
inline constexpr int kImageProfileSizeMismatch = 4004;
inline constexpr int kImageProfileTagOutOfBounds = 4005;
inline constexpr int kImageProfileUnsupportedVersion = 4006;
inline constexpr int kImageProfileMissingTag = 4007;
inline constexpr int kImageProfileTooLarge = 4008;
inline constexpr int kImageProfileUnsupported = 4009;
inline constexpr int kImageProfileInvalidTagData = 4010;

// Allocation failure, converted from std::bad_alloc at the API boundary
// so no exception crosses a public function (ORDER 55 rule 19).
inline constexpr int kImageAllocationFailed = 4011;

// Canonical decode entry (ORDER 55 rules 38-39, PR 2; 4012-4020). Each
// refusal class in rule 39 has its own named code so a caller can tell a
// truncated file from a lying header without opening the bytes. The #86
// format codecs report through the 6000-series codes in format_errors.hpp;
// decode() maps them onto this range and preserves the original code and
// message text in the returned error message:
//   6001 kInvalidDocument      -> kImageDecodeFailed
//   6002 kBadFormat            -> kImageDecodeFailed, or kImageTruncatedFile
//                                 when the decode layer's structural pre-check
//                                 (or the codec message) identifies truncation
//   6003 kUnsupportedFeature   -> kImageDecodeFailed
//   6004 kLimitExceeded        -> kImageDecodedTooLarge
//   6005 kCompressionError     -> kImageDecodeFailed
//   6006 kReadOnlyDocument     -> kImageDecodeFailed
//   6007 kRecognisedNotRendered-> kImageUnsupportedFormat
//   6008 kTruncatedDocument  -> kImageTruncatedFile
// Profile errors (4002-4010) pass through unchanged: a malformed embedded
// ICC profile keeps its specific profile code.
inline constexpr int kImageUnsupportedFormat = 4012;
inline constexpr int kImageTruncatedFile = 4013;
inline constexpr int kImageDimensionTooLarge = 4014;
inline constexpr int kImageDecodedTooLarge = 4015;
inline constexpr int kImageSizeOverflow = 4016;
inline constexpr int kImageDecodeTimeout = 4017;
inline constexpr int kImageMultiFrameUnsupported = 4018;
inline constexpr int kImageFileTooLarge = 4019;
inline constexpr int kImageDecodeFailed = 4020;

}  // namespace qcore::image::errors
