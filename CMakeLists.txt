# QASSIMZ Core — root build file (Phase 1: build infrastructure).
# C++20 baseline; C++23 only where verified (SPEC V2.1).
cmake_minimum_required(VERSION 3.28)

project(qassimz-core
  VERSION 0.2.1
  DESCRIPTION "QASSIMZ Core — native C++20 desktop platform"
  LANGUAGES CXX
)

# --- C++ standard -----------------------------------------------------------
# Default 20. Opt in to 23 only through the preset (windows-msvc-release-cxx23).
set(QASSIMZ_CXX_STANDARD 20 CACHE STRING "C++ standard for the whole tree (20 or 23)")
set_property(CACHE QASSIMZ_CXX_STANDARD PROPERTY STRINGS 20 23)
if(NOT QASSIMZ_CXX_STANDARD STREQUAL "20" AND NOT QASSIMZ_CXX_STANDARD STREQUAL "23")
  message(FATAL_ERROR "QASSIMZ_CXX_STANDARD must be 20 or 23, got: ${QASSIMZ_CXX_STANDARD}")
endif()

set(CMAKE_CXX_STANDARD ${QASSIMZ_CXX_STANDARD})
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# --- Options ----------------------------------------------------------------
option(QASSIMZ_BUILD_TESTS "Build the qcore-base test suite" ON)
option(QASSIMZ_ENABLE_MSVC_ANALYZE "Enable MSVC /analyze (Windows only)" OFF)
option(QASSIMZ_ENABLE_CLANG_TIDY "Run clang-tidy during the build" OFF)
option(QASSIMZ_ENABLE_ASAN "Build with AddressSanitizer" OFF)

# --- Shared compiler helpers (warnings, /analyze, ASan, clang-tidy) ---------
include(cmake/QassimzCompiler.cmake)

enable_testing()

# gtest_discover_tests runs each test exe at build time to list its
# tests; the 5s default discovery timeout killed main run #98's
# /analyze job on a loaded runner. One mechanism for every test
# target. This is headroom, not a hang fix: the analyze job prints
# real --gtest_list_tests times so a genuine hang stays visible.
set(CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_TIMEOUT 30)

# Run #111 proved this global variable alone is NOT sufficient evidence:
# the /analyze job still hit the 5s default on qcore-base-tests despite
# the set() above. Every gtest_discover_tests call site therefore passes
# DISCOVERY_TIMEOUT 30 explicitly, and the effective value is printed at
# configure time so the log — not the file — is the proof.
message(STATUS
  "CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_TIMEOUT=${CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_TIMEOUT}")

add_subdirectory(engine/qcore-base)
add_subdirectory(engine/qcore-logging)
add_subdirectory(engine/qcore-security)
add_subdirectory(engine/qcore-diagnostics)
add_subdirectory(engine/qcore-ipc)
add_subdirectory(engine/qcore-json)
add_subdirectory(engine/qcore-storage)

# Phase 3 host (Windows only): the native application host library + the
# qassimz-host executable. Other platforms skip them (Win32 + WebView2).
if(WIN32)
  add_subdirectory(engine/qcore-host)
  add_subdirectory(apps/qassimz-host)
  # Phase 4 Step 2 demo worker (Windows only: Named Pipes transport).
  add_subdirectory(apps/qassimz-ipc-worker)
endif()
