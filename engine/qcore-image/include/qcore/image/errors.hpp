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

}  // namespace qcore::image::errors
