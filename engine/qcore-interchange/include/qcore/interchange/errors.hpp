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
// Timeline verbs (timeline_edits.hpp). Each refusal names one thing the
// edit cannot do, so a caller can tell the user which, rather than
// discovering that something was clamped.
inline constexpr int kEditUnknownClip = 5011;
inline constexpr int kEditTrackNotOrdered = 5012;
inline constexpr int kEditOverlap = 5013;
inline constexpr int kEditEmptyResult = 5014;
inline constexpr int kEditNoBoundary = 5015;
inline constexpr int kEditNoNeighbour = 5016;
inline constexpr int kEditNoHandle = 5017;
inline constexpr int kEditDuplicateId = 5018;

[[nodiscard]] inline qcore::error make_error(int code, std::string message) {
  return qcore::make_error(code, std::move(message), kCategory);
}

}  // namespace qcore::interchange::errors
