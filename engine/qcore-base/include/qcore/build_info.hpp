// qcore::build_info — honest build provenance (Phase 1 minimal slice).
#pragma once

#include <string>

namespace qcore {

// Compiler name: "MSVC", "Clang", "GCC", or "Unknown".
std::string compiler_name();

// Compiler version string (MSVC: _MSC_VER; Clang/GCC: __VERSION__).
std::string compiler_version();

// The __cplusplus value (e.g. 202002L for C++20, 202302L for C++23).
long cxx_standard();

// CMAKE_BUILD_TYPE at configure time, or "Unknown".
std::string build_type();

// Short git commit at configure time, or "unknown" when unavailable.
// Never faked: "unknown" is the honest value outside a git checkout.
std::string git_commit();

}  // namespace qcore
