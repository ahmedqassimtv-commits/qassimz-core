#include "qcore/error.hpp"

#include <utility>

namespace qcore {

std::string error::to_string() const {
  return "[" + category + ":" + std::to_string(code) + "] " + message;
}

error make_error(int code, std::string message, std::string category) {
  return error{code, std::move(message), std::move(category)};
}

}  // namespace qcore
