# QASSIMZ Core — root build file (Phase 1: build infrastructure).
# C++20 baseline; C++23 only where verified (SPEC V2.1).
cmake_minimum_required(VERSION 3.28)

project(qassimz-core
  VERSION 0.3.0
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
option(QASSIMZ_STANDARD_USER_TESTS
  "Build standard-user-only tests (need a non-admin session; hosted CI runners are administrators)" OFF)
option(QASSIMZ_ENABLE_MSVC_ANALYZE "Enable MSVC /analyze (Windows only)" OFF)
option(QASSIMZ_ENABLE_CLANG_TIDY "Run clang-tidy during the build" OFF)
option(QASSIMZ_ENABLE_ASAN "Build with AddressSanitizer" OFF)
# Phase 1.5: import the pinned Skia artifacts and build the link smoke. OFF
# until the first skia-win-x64-* artifacts are published by build-skia.yml;
# flipping it on is the one line that moves Skia into every configuration of
# the main matrix. See docs/build/configuration-matrix.md.
option(QASSIMZ_WITH_SKIA "Import the pinned Skia artifacts and build the link smoke" OFF)
# ThreadSanitizer, Linux only (E0.6): MSVC has no TSAN, and the two sanitizers
# cannot share a binary. Its own preset, its own CI job.
option(QASSIMZ_ENABLE_TSAN "Build with ThreadSanitizer (Linux only)" OFF)
option(QASSIMZ_ALLOW_UNSIGNED_WORKER
  "Development override: host starts the worker without trust checks (loud UNSIGNED warning). Never in a release build." OFF)
# Order 52: the unsigned-worker override must be impossible in a
# release artifact. The release presets force it OFF (default);
# configuring it ON in a release configuration fails the build.
if(QASSIMZ_ALLOW_UNSIGNED_WORKER)
  string(TOUPPER "${CMAKE_BUILD_TYPE}" _qassimz_build_type_upper)
  if(CMAKE_CONFIGURATION_TYPES OR NOT _qassimz_build_type_upper STREQUAL "DEBUG")
    message(FATAL_ERROR
      "QASSIMZ_ALLOW_UNSIGNED_WORKER is a development override and "
      "must only be ON in a single-config Debug build "
      "(CMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE})")
  endif()
endif()

# --- Shared compiler helpers (warnings, /analyze, ASan, clang-tidy) ---------
include(cmake/QassimzCompiler.cmake)

# --- Pinned MSVC STL pair, in one place, before any target exists -----------
# Runtime library, _ITERATOR_DEBUG_LEVEL, _HAS_STD_BYTE and /Zc:__cplusplus per
# configuration. It has to run before the first add_subdirectory: it applies
# directory-scope flags, and a target created earlier would miss them.
include(cmake/QassimzStlFlags.cmake)

enable_testing()

# gtest_discover_tests runs each test exe at build time to list its
# tests; the 5s default discovery timeout killed main run #98's
# /analyze job on a loaded runner. One mechanism for every test
# target. This is headroom, not a hang fix: the analyze job prints
# real --gtest_list_tests times so a genuine hang stays visible.
# Run #111 proved the global variable alone is NOT sufficient evidence:
# the /analyze job still hit the 5s default on qcore-base-tests despite
# the global being set (run #112's configure log prints it as 30; the
# GoogleTest module does not apply it as the per-call default). The
# value therefore lives in ONE project variable, every
# gtest_discover_tests call site passes it explicitly (no literal
# numbers at call sites), configure fails if the two ever disagree,
# and both values are printed so the log — not the file — is the proof.
set(QASSIMZ_GTEST_DISCOVERY_TIMEOUT 60 CACHE STRING
  "Per-executable gtest discovery timeout in seconds")
set(CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_TIMEOUT
  ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT})
if(NOT "${CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_TIMEOUT}" STREQUAL
    "${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}")
  message(FATAL_ERROR
    "gtest discovery timeout mismatch: global=${CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_TIMEOUT} project=${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}")
endif()
message(STATUS
  "QASSIMZ_GTEST_DISCOVERY_TIMEOUT=${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}")
message(STATUS
  "CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_TIMEOUT=${CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_TIMEOUT}")

# D-17: one shared per-test TIMEOUT for every gtest target, so a
# hung test fails by name in minutes instead of burning the CI
# job (run #130 burned six hours). Every gtest_discover_tests call
# site passes PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT}; the
# check_timeouts gate fails if any discovered test lacks it.
set(QASSIMZ_TEST_TIMEOUT 180 CACHE STRING
  "Per-test CTest TIMEOUT in seconds for every gtest target")
message(STATUS "QASSIMZ_TEST_TIMEOUT=${QASSIMZ_TEST_TIMEOUT}")

if(WIN32)
  # unofficial-sodium is found once, here at the root: imported
  # targets are directory-scoped, and qcore-security's STATIC
  # PRIVATE link surfaces as $<LINK_ONLY:...> in consumers, so
  # per-directory find_package calls kept multiplying (run
  # #169). One root call makes the target visible everywhere.
  find_package(unofficial-sodium CONFIG REQUIRED)
endif()

add_subdirectory(engine/qcore-base)
add_subdirectory(engine/qcore-logging)
add_subdirectory(engine/qcore-security)
add_subdirectory(engine/qcore-diagnostics)
add_subdirectory(engine/qcore-ipc)
add_subdirectory(engine/qcore-livelink)
add_subdirectory(engine/qcore-json)
add_subdirectory(engine/qcore-metadata)
add_subdirectory(engine/qcore-app)
add_subdirectory(engine/qcore-storage)
add_subdirectory(engine/qcore-fonts)
# ORDER 55 Part 2 + ORDER 56: the image pipeline module. Portable, so it builds
# on every platform; its Win32 backends arrive in later PRs.
add_subdirectory(engine/qcore-image)
add_subdirectory(engine/qcore-vector)
add_subdirectory(engine/qcore-color)
add_subdirectory(engine/qcore-render)
add_subdirectory(engine/qcore-gpu)
# ORDER 65 item 1: the time base (ticks, rational rates, timecode, frame
# descriptor). L3, portable. qcore-interchange re-exports the tick constant
# from here, so this directory is added before it.
add_subdirectory(engine/qcore-media)
# audio Stage A: the audio engine (sample formats, buffer and block descriptors,
# the f32 mix bus, the metering path). L3, portable, links qcore-base only.
add_subdirectory(engine/qcore-audio)
add_subdirectory(engine/qcore-video)
# ORDER 68 Stage A: the text engine (styles, glyphs, shaped runs, lines).
# L3, portable; Stage A links no shaping engine and opens no font.
add_subdirectory(engine/qcore-text)
# ORDER 65 item 2: the typed property model (properties, keyframe tracks,
# objects). L3, portable, built on qcore-media for the tick.
add_subdirectory(engine/qcore-project)
add_subdirectory(engine/qcore-interchange)

# ORDER 55 Part 3 PR 5: the document command stack module. Portable,
# so it builds on every platform; document/save arrives in PR 6.
add_subdirectory(engine/qcore-doc)

# ORDER 65 item 5: the C ABI plugin module (loader, registry, builtin importer and
# effect). L3, portable; it loads .qplug modules that include the public header
# only, so a plugin never links the engine.
add_subdirectory(engine/qcore-plugin)

# Phase 3 host (Windows only): the native application host library + the
# qassimz-host executable. Other platforms skip them (Win32 + WebView2).
if(WIN32)
  add_subdirectory(engine/qcore-host)
  # Codec layer (Windows only for now): FFmpeg from vcpkg at the pinned
  # baseline, GPL feature per the owner's 2026-12-11 decision. Decoding runs
  # in the worker process, so the module sits beside the host that spawns it.
  # Reversible: when the codec has to go portable, drop the platform filter on
  # the ffmpeg dependency in vcpkg.json and move this line out of if(WIN32).
  add_subdirectory(engine/qcore-codec)
  add_subdirectory(apps/qassimz-host)
  # Phase 4 Step 2 demo worker (Windows only: Named Pipes transport).
  add_subdirectory(apps/qassimz-ipc-worker)
  # ORDER 66 Stage B: FontDraft, the fonts app (Windows host + WebView2).
  add_subdirectory(apps/fontdraft)
  # A real WebView2 in CI: hidden window, mapped temp folder, real navigation.
  # Registered as a CTest test so the Windows legs run it.
  add_subdirectory(apps/webview-smoke)
  add_subdirectory(apps/spike-dcomp-webview)
  # GAP-02 manual smoke binary (Issue #26): real-Defender / non-admin
  # DPAPI proof on the owner's machine. Not a shipped product.
  add_subdirectory(apps/qassimz-smoke)
elseif(QASSIMZ_BUILD_TESTS)
  # CI-02 (defect sweep Commit 11): the apps' portable test suites
  # (host paths/lock, worker demo-handler gating) build and run on
  # Linux; the WIN32 executables stay Windows-only above.
  add_subdirectory(apps/qassimz-host/tests)
  add_subdirectory(apps/qassimz-ipc-worker/tests)
  # ORDER 66 Stage B: FontDraft's bridge payload suites are portable.
  add_subdirectory(apps/fontdraft/tests)
  # ORDER 54 Stage 1 PR 1: the activation record's portable test
  # suite. The qcore-host library itself stays Windows-only above;
  # activation.cpp is portable, so its pure tests also run on Linux.
  add_subdirectory(engine/qcore-host/tests)
endif()

# --- Skia link smoke (Phase 1.5) --------------------------------------------
# Imports the pinned artifacts (cmake/SkiaImported.cmake) and builds
# tests/skia_link_smoke.cpp against them in every configuration this tree is
# configured for. The module refuses a missing artifact with the fetch
# instructions instead of skipping quietly, so turning this on is a commitment,
# not a switch that silently does nothing.
if(QASSIMZ_WITH_SKIA)
  include(cmake/SkiaImported.cmake)
  add_subdirectory(tests/skia)
endif()
