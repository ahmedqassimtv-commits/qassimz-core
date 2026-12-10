// Internal helper: build a qcore::error in the qcore.audio category.
// Not a public header; nothing outside engine/qcore-audio includes it.
#pragma once

#include <string>
#include <utility>

#include "qcore/audio/errors.hpp"
#include "qcore/error.hpp"

namespace qcore::audio::detail {

[[nodiscard]] inline qcore::error audio_error(int code, std::string message) {
  return qcore::make_error(code, std::move(message), errors::kCategory);
}

}  // namespace qcore::audio::detail
