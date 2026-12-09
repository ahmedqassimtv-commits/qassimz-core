// One place that builds a qcore::plugin error, so every refusal in this module
// carries the same category string.
#pragma once

#include <string>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/plugin/errors.hpp"

namespace qcore::plugin::detail {

[[nodiscard]] inline qcore::error plugin_error(int code, std::string message) {
  return qcore::make_error(code, std::move(message), errors::kCategory);
}

}  // namespace qcore::plugin::detail
