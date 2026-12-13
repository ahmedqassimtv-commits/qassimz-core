#pragma once

#include "qcore/result.hpp"

namespace qassimz::worker {

// Opt-in diagnostic used against the staged executable before packaging.
// The normal worker launch does not load FFmpeg.
qcore::result<void> check_packaged_codec_runtime();

}  // namespace qassimz::worker
