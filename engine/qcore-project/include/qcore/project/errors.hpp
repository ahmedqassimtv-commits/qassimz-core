// qcore::project error values (ORDER 65 item 2, Stage C).
//
// Category "qcore.project". As in qcore-media, the module reports through the
// common codes in qcore/error.hpp rather than a block of its own:
// docs/ENGINE_API.md section 2 assigns no block to a new module and the block
// manifest lives in a gate script that ORDER 65 rule 9 forbids editing. A
// dedicated block is an owner decision taken in the same change as the table
// row and the manifest entry.
#pragma once

#include "qcore/error.hpp"

namespace qcore::project::errors {

// The category string every qcore::project error carries.
inline constexpr const char* kCategory = "qcore.project";

// A duplicate property id, a duplicate keyframe position, a duplicate object
// number or GUID, a malformed class id.
inline constexpr int kInvalidArgument = qcore::errors::kInvalidArgument;

// A reference that names no object in the table. Named here because a caller
// distinguishes "this reference is dangling" from "this table has no rows".
inline constexpr int kDanglingReference = qcore::errors::kNotFound;

// A property id the set does not hold.
inline constexpr int kUnknownProperty = qcore::errors::kNotFound;

}  // namespace qcore::project::errors
