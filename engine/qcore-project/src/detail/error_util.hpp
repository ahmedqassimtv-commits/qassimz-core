// Internal helper: build a qcore::error in the qcore.project category.
// Not a public header; nothing outside engine/qcore-project includes it.
#pragma once

#include <string>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/project/errors.hpp"

namespace qcore::project::detail {

[[nodiscard]] inline qcore::error project_error(int code, std::string message) {
  return qcore::make_error(code, std::move(message), errors::kCategory);
}

}  // namespace qcore::project::detail
