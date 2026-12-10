// Internal helper: build a qcore::error in the qcore.video category.
// Not a public header; nothing outside engine/qcore-video includes it.
#pragma once

#include <string>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/video/errors.hpp"

namespace qcore::video::detail {

[[nodiscard]] inline qcore::error video_error(int code, std::string message) {
  return qcore::make_error(code, std::move(message), errors::kCategory);
}

}  // namespace qcore::video::detail
