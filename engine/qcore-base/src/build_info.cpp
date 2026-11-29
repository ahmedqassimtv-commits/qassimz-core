#include "qcore/build_info.hpp"

namespace qcore {

std::string compiler_name() {
#if defined(_MSC_VER)
  return "MSVC";
#elif defined(__clang__)
  return "Clang";
#elif defined(__GNUC__)
  return "GCC";
#else
  return "Unknown";
#endif
}

std::string compiler_version() {
#if defined(_MSC_VER)
  return std::to_string(_MSC_VER);
#elif defined(__clang__) || defined(__GNUC__)
  return __VERSION__;
#else
  return "Unknown";
#endif
}

long cxx_standard() { return __cplusplus; }

std::string build_type() { return QCORE_BUILD_TYPE; }

std::string git_commit() { return QCORE_GIT_COMMIT; }

}  // namespace qcore
