// Internal helper: build a qcore::error in the qcore.media category.
// Not a public header; nothing outside engine/qcore-media includes it.
#pragma once

#include <string>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/media/errors.hpp"

namespace qcore::media::detail {

[[nodiscard]] inline qcore::error media_error(int code, std::string message) {
  return qcore::make_error(code, std::move(message), errors::kCategory);
}

}  // namespace qcore::media::detail
