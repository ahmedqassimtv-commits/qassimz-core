# Skia link smoke — CMake wiring (Phase 1.5).
#
# This directory is usable two ways, and both are exercised in CI:
#
#   1. In-tree: the root CMakeLists adds it when QASSIMZ_WITH_SKIA=ON. The
#      target then builds in every configuration the root is configured for.
#
#   2. Standalone: .github/workflows/build-skia.yml configures this directory on
#      its own, once per configuration, against the artifacts it just published.
#      Standalone keeps the gate cheap: no gtest, no engine modules, no WebView2,
#      just the import module, the pinned STL flags and one translation unit.
#
#      cmake -S tests/skia -B out/smoke/debug -G Ninja \
#            -DCMAKE_BUILD_TYPE=Debug \
#            -DCMAKE_TOOLCHAIN_FILE=<repo>/third_party/vcpkg/scripts/buildsystems/vcpkg.cmake \
#            -DVCPKG_MANIFEST_DIR=<repo> \
#            -DQASSIMZ_SKIA_ARTIFACT_DIR=<repo>/third_party/skia-artifacts

get_filename_component(_qassimz_repo_root "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  # Standalone mode. Nothing here may depend on the root project: a gate that
  # needs the whole tree configured is a gate that gets skipped.
  cmake_minimum_required(VERSION 3.28)
  project(qassimz-skia-link-smoke
    DESCRIPTION "Link smoke for the pinned Skia artifacts"
    LANGUAGES CXX)
  set(CMAKE_CXX_STANDARD 20)
  set(CMAKE_CXX_STANDARD_REQUIRED ON)
  set(CMAKE_CXX_EXTENSIONS OFF)
  include("${_qassimz_repo_root}/cmake/QassimzStlFlags.cmake")
  include("${_qassimz_repo_root}/cmake/SkiaImported.cmake")
  set(_qassimz_skia_smoke_standalone ON)
else()
  # In-tree mode: the root included cmake/SkiaImported.cmake already, so the
  # imported targets exist.
  set(_qassimz_skia_smoke_standalone OFF)
endif()

add_executable(skia-link-smoke "${_qassimz_repo_root}/tests/skia_link_smoke.cpp")

# Skia::Skia resolves to the artifact that matches the configuration being
# built, so this one line is the whole point of the gate.
target_link_libraries(skia-link-smoke PRIVATE Skia::Skia)

if(COMMAND qassimz_configure_target)
  # In-tree: the project-wide warnings, /WX, CFG/CET and sanitizer wiring.
  qassimz_configure_target(skia-link-smoke)
else()
  # Standalone: the same warning discipline, without the rest of the tree.
  if(MSVC)
    target_compile_options(skia-link-smoke PRIVATE /W4 /WX /permissive- /EHsc)
    # The ASan leg proves the release artifact also links under /fsanitize=address,
    # which is the configuration windows-msvc-asan consumes it in.
    if(QASSIMZ_ENABLE_ASAN)
      target_compile_options(skia-link-smoke PRIVATE /fsanitize=address)
      target_link_options(skia-link-smoke PRIVATE /fsanitize=address)
    endif()
  else()
    target_compile_options(skia-link-smoke PRIVATE -Wall -Wextra -Wpedantic -Werror)
  endif()
endif()

# --- ASan and the STL's container annotations --------------------------------
# /fsanitize=address switches the MSVC STL's container annotations on, and the
# annotation state is part of the link contract: every object that includes a
# standard header carries
#
#   #pragma detect_mismatch("annotate_string",   "1")
#   #pragma detect_mismatch("annotate_vector",   "1")
#   #pragma detect_mismatch("annotate_optional", "1")
#
# when the annotations are active and the same three records with the value "0"
# when they are not (stl/inc/__msvc_sanitizer_annotate_container.hpp). skia.lib is
# built without ASan and carries "0"; an instrumented translation unit carries
# "1", and the linker refuses the pair: one LNK2038 per Skia object, then
# LNK1319. There is no flag that downgrades those records, so the instrumented
# side has to agree with the uninstrumented library or this leg cannot link.
#
# _DISABLE_STL_ANNOTATION is the umbrella the header documents for exactly this
# ("Disable ASan annotations in the standard library"): it defines
# _DISABLE_STRING_ANNOTATION, _DISABLE_VECTOR_ANNOTATION and
# _DISABLE_OPTIONAL_ANNOTATION itself, which are the three families the linker
# named, and it keeps covering them if the STL grows a fourth.
#
# Scoped to this target and to the ASan configuration. The other three legs keep
# the annotations, which are a real check on instrumented code.
#
# What this gives up, on the ASan leg only: container annotations for every
# standard container the smoke translation unit instantiates, not just the ones
# it passes to Skia, because the switch is per translation unit. ASan's heap,
# stack and use-after-free checks are unaffected, and the leg still proves what
# it exists for: the release artifact links into a /fsanitize=address binary with
# the ASan runtime, and the result runs. Skia's internals were never instrumented
# on this leg, so the checks lost here were one-sided to begin with. Keeping them
# would take a second Skia artifact built with ASan, which is a different gate.
if(MSVC AND QASSIMZ_ENABLE_ASAN)
  target_compile_definitions(skia-link-smoke PRIVATE _DISABLE_STL_ANNOTATION)
endif()

# Not registered with CTest: a link failure must fail the build, and a CTest
# entry would also move the JUnit count gates. build-skia.yml runs the binary
# directly so a runtime failure (a bad PNG, a mismatched STL at run time) is
# still caught.
