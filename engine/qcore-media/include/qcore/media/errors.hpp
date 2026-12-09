// qcore::media error values (ORDER 65 item 1, Stage B).
//
// Category "qcore.media". The module reports through the common codes in
// qcore/error.hpp (0-5) instead of a block of its own, for two reasons that
// are both visible in the tree: docs/ENGINE_API.md section 2 assigns no block
// to a new module, and the block manifest is inside a gate script
// (.github/scripts/check_error_code_blocks.py), which ORDER 65 rule 9 forbids
// changing. The table already permits the common codes per library, matched
// together with the category, which is what `config` and `logging` do.
// A dedicated block for qcore-media is an owner decision, not an
// implementer's: it needs a row in docs/ENGINE_API.md and a manifest entry in
// that gate script in the same change.
#pragma once

#include "qcore/error.hpp"

namespace qcore::media::errors {

// The category string every qcore::media error carries.
inline constexpr const char* kCategory = "qcore.media";

// A rate whose num or den is not positive; a frame or tick value whose
// conversion would overflow int64; a malformed or out-of-range timecode; a
// frame descriptor whose fields do not describe a buffer.
inline constexpr int kInvalidArgument = qcore::errors::kInvalidArgument;

// An unknown pixel format, or drop-frame timecode asked for on a rate that has
// no drop-frame convention (anything but 30000/1001 and 60000/1001).
inline constexpr int kUnsupported = qcore::errors::kUnsupported;

}  // namespace qcore::media::errors
