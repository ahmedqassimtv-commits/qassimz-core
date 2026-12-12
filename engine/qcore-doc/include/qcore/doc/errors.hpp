#pragma once

// qcore-doc error codes (ORDER 55, Part 3, PR 5; rules 46, 47, 49).
//
// Category "qcore.doc"; codes 8000-8099 are reserved for this module
// (docs/ENGINE_API.md section 2). Codes are stable once published:
// never renumber, never reuse a retired code.
//
// There is deliberately no kDocCommandFailed / kDocUndoFailed code:
// when a command's redo() or undo() fails, undo_stack propagates the
// command's own qcore::error unchanged (category and code), so the
// caller sees the failing command's error, not a stack wrapper.

#include "qcore/error.hpp"

namespace qcore::doc::errors {

inline constexpr int kDocNothingToUndo = 8000;
inline constexpr int kDocNothingToRedo = 8001;
inline constexpr int kDocNestedMacro = 8002;
inline constexpr int kDocMacroNotOpen = 8003;
// Reserved: allocated now to keep the 8000-8099 range table stable.
// Not returned by any PR 5 stack operation; the jobs integration
// (Part 5, PR 2; rule 69) returns it when a document mutation is
// attempted while a job is in flight.
inline constexpr int kDocJobInFlight = 8004;
inline constexpr int kDocNullCommand = 8005;
inline constexpr int kDocNullListener = 8006;
inline constexpr int kDocUnknownListener = 8007;
inline constexpr int kDocMacroOpen = 8008;
inline constexpr int kDocNoTimeline = 8009;
inline constexpr int kDocNoSuchTrack = 8010;

// A remove_keyframe for a position the track does not hold. An alias of the
// common kNotFound, named here because a caller distinguishes "there is no
// keyframe at this position" from "this property has no track at all"; the
// 8000-8099 block stays as documented and no number is added to it.
inline constexpr int kDocNoKeyframeAtPosition = qcore::errors::kNotFound;

inline constexpr const char* kCategory = "qcore.doc";

}  // namespace qcore::doc::errors
