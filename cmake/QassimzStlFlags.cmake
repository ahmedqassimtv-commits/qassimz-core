# Pinned MSVC STL consistency flags — Phase 1.5, one place, every configuration.
#
# Why this file exists: the Debug and Release CRTs differ in more than /MD vs
# /MDd. They also differ in _ITERATOR_DEBUG_LEVEL, so any translation unit that
# passes an STL type across the boundary of a library built for the other
# configuration fails with LNK2038 (_ITERATOR_DEBUG_LEVEL mismatch) or, worse,
# links and corrupts at run time. Skia is shipped as two prebuilt artifacts
# (skia-win-x64-release, skia-win-x64-debug), one per CRT and one per
# _ITERATOR_DEBUG_LEVEL, so this tree has to pin the pair explicitly instead of
# inheriting whatever CMake's defaults happen to be.
#
# The pinned matrix (docs/build/configuration-matrix.md is the prose version):
#
#   configuration    runtime library          _ITERATOR_DEBUG_LEVEL   Skia artifact
#   Debug            /MDd (MultiThreadedDebugDLL)   2                skia-win-x64-debug
#   RelWithDebInfo   /MD  (MultiThreadedDLL)        0                skia-win-x64-release
#   Release          /MD  (MultiThreadedDLL)        0                skia-win-x64-release
#   MinSizeRel       /MD  (MultiThreadedDLL)        0                skia-win-x64-release
#
# RelWithDebInfo is the daily default: /MD plus debug info plus optimizations,
# and it consumes the release artifact. A Skia built with is_debug=true is slow
# enough that it is unusable behind a 120 Hz UI, so Debug is opt-in for a
# specific hunt, not the working configuration.
#
# Include this module once, at the top of the root CMakeLists, before any
# add_subdirectory: add_compile_options below applies to every target created
# afterwards. It is deliberately not a per-target function, because a target
# that opted out would be exactly the mismatch this file prevents.
include_guard(GLOBAL)

if(NOT MSVC)
  message(STATUS
    "QassimzStlFlags: non-MSVC toolchain (${CMAKE_CXX_COMPILER_ID}); "
    "the MSVC STL pair is not applicable and nothing is pinned")
  return()
endif()

# --- 1. Runtime library per configuration -----------------------------------
# CMP0091 (CMake 3.15+) makes CMAKE_MSVC_RUNTIME_LIBRARY the only authority for
# /MD, /MDd, /MT, /MTd. Pinning it here means a preset, a toolchain file or a
# stray cache entry cannot silently move the tree onto the static CRT, which
# would conflict with Skia's /MD on the first link.
set(_qassimz_expected_runtime "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
if(DEFINED CMAKE_MSVC_RUNTIME_LIBRARY
   AND NOT "${CMAKE_MSVC_RUNTIME_LIBRARY}" STREQUAL ""
   AND NOT "${CMAKE_MSVC_RUNTIME_LIBRARY}" STREQUAL "${_qassimz_expected_runtime}")
  message(FATAL_ERROR
    "CMAKE_MSVC_RUNTIME_LIBRARY is '${CMAKE_MSVC_RUNTIME_LIBRARY}', but this "
    "tree pins '${_qassimz_expected_runtime}' (dynamic CRT: /MD everywhere, "
    "/MDd in Debug). The pinned Skia artifacts are built against the dynamic "
    "CRT; a static-CRT (/MT, /MTd) build cannot link against them. See "
    "cmake/QassimzStlFlags.cmake and docs/build/configuration-matrix.md.")
endif()
set(CMAKE_MSVC_RUNTIME_LIBRARY "${_qassimz_expected_runtime}" CACHE STRING
  "MSVC runtime library; pinned by cmake/QassimzStlFlags.cmake (dynamic CRT)" FORCE)

# A hand-written /MT or /MTd in the global flag string would fight the
# generator expression above and produce a confusing "mismatch detected"
# message from the linker instead of a clear one from configure.
foreach(_qassimz_flag_var CMAKE_C_FLAGS CMAKE_CXX_FLAGS)
  if("${${_qassimz_flag_var}}" MATCHES "(^|[ \t])/(MT|MTd)([ \t]|$)")
    message(FATAL_ERROR
      "${_qassimz_flag_var} contains a static-CRT flag (/MT or /MTd): "
      "'${${_qassimz_flag_var}}'. The runtime library is pinned to the dynamic "
      "CRT in cmake/QassimzStlFlags.cmake; remove the flag from the preset or "
      "the environment. See docs/build/configuration-matrix.md.")
  endif()
endforeach()

# --- 2. Per-configuration STL constants -------------------------------------
# _ITERATOR_DEBUG_LEVEL: 2 in Debug (checked iterators, matching a /MDd Skia),
# 0 everywhere else (matching a /MD Skia). _HAS_STD_BYTE: 1 everywhere, the
# MSVC STL default, pinned so no translation unit can flip std::byte away and
# change the ABI of anything Skia hands us. /Zc:__cplusplus: MSVC otherwise
# reports __cplusplus as 199711L; the real standard matters to any header that
# switches on it (qcore::cxx_standard() reports it, and Skia's headers are
# C++17-shaped).
#
# These are command-line definitions on purpose: an in-source #define would be
# invisible to the linker's /FAILIFMISMATCH comparison and would defeat the
# point.
add_compile_options(
  "$<$<CONFIG:Debug>:/D_ITERATOR_DEBUG_LEVEL=2>"
  "$<$<NOT:$<CONFIG:Debug>>:/D_ITERATOR_DEBUG_LEVEL=0>"
  "/D_HAS_STD_BYTE=1"
  "/Zc:__cplusplus"
)

# --- 3. Make the resolved pair visible in the configure log ------------------
# The log is the evidence, not this file: a build log that prints the pair for
# the configuration it is building cannot be read as a claim.
if(CMAKE_BUILD_TYPE)
  string(TOUPPER "${CMAKE_BUILD_TYPE}" _qassimz_config_upper)
  if(_qassimz_config_upper STREQUAL "DEBUG")
    set(_qassimz_idl 2)
    set(_qassimz_crt "/MDd")
    set(_qassimz_skia_artifact "skia-win-x64-debug")
  elseif(_qassimz_config_upper STREQUAL "RELWITHDEBINFO"
         OR _qassimz_config_upper STREQUAL "RELEASE"
         OR _qassimz_config_upper STREQUAL "MINSIZEREL")
    set(_qassimz_idl 0)
    set(_qassimz_crt "/MD")
    set(_qassimz_skia_artifact "skia-win-x64-release")
  else()
    message(FATAL_ERROR
      "Unsupported CMAKE_BUILD_TYPE '${CMAKE_BUILD_TYPE}'. The pinned STL "
      "matrix covers Debug, RelWithDebInfo, Release and MinSizeRel only; add "
      "the configuration to cmake/QassimzStlFlags.cmake and to "
      "docs/build/configuration-matrix.md together, and make sure the Skia "
      "artifact it consumes exists.")
  endif()
  message(STATUS
    "QassimzStlFlags: ${CMAKE_BUILD_TYPE} -> ${_qassimz_crt}, "
    "_ITERATOR_DEBUG_LEVEL=${_qassimz_idl}, _HAS_STD_BYTE=1, /Zc:__cplusplus, "
    "Skia artifact ${_qassimz_skia_artifact}")
else()
  message(STATUS
    "QassimzStlFlags: multi-config generator; the pinned pair is applied per "
    "configuration (Debug -> /MDd IDL=2, others -> /MD IDL=0)")
endif()
