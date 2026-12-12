# Imported targets for the pinned Skia artifacts — Phase 1.5.
#
# Skia is not a vcpkg port here on purpose: the vcpkg port trails upstream,
# builds with settings we did not choose, and can change without us asking.
# Skia is built by .github/workflows/build-skia.yml at a pinned commit, published
# as a GitHub release asset, and imported here as an IMPORTED target. CMake
# stays the only build system an engineer has to see.
#
# Two artifacts come from the same commit and the same GN settings; the only
# difference is the configuration:
#
#   skia-win-x64-release   is_debug=false   /MD    _ITERATOR_DEBUG_LEVEL=0
#   skia-win-x64-debug     is_debug=true    /MDd   _ITERATOR_DEBUG_LEVEL=2
#
# Consuming configuration -> artifact:
#
#   Debug                          -> skia-win-x64-debug
#   RelWithDebInfo (daily default) -> skia-win-x64-release
#   Release                        -> skia-win-x64-release
#   MinSizeRel                     -> skia-win-x64-release
#
# The release artifact is also what the ASan preset consumes: windows-msvc-asan
# is already /MD, so ASan needs no separate Skia build.
#
# Targets created:
#   Skia::win-x64-release, Skia::win-x64-debug   the artifacts themselves
#   Skia::Skia                                   the one to link; resolves to
#                                                the right artifact per config
#
# The artifact layout this module expects (what build-skia.yml stages):
#   <QASSIMZ_SKIA_ARTIFACT_DIR>/skia-win-x64-release/
#     lib/skia.lib
#     include/...            (Skia's public headers, e.g. include/core/SkSurface.h)
#     gen/...                (generated headers, when the build produces any)
#     skia-artifact.json     (provenance: commit, configuration, GN args)
#
# The prose version of all of this, including how to fetch or build the
# artifacts locally and the rule for bumping the pin, is
# docs/build/configuration-matrix.md.
include_guard(GLOBAL)

if(NOT WIN32)
  # The published artifacts are win-x64 only. macOS (arm64-osx, Metal) and
  # Linux (Vulkan) artifacts arrive with their own lanes; until then an import
  # on another platform is a mistake worth stopping at configure time rather
  # than an empty link line.
  message(FATAL_ERROR
    "cmake/SkiaImported.cmake currently imports the Windows x64 artifacts only "
    "(skia-win-x64-release / skia-win-x64-debug). Host: ${CMAKE_HOST_SYSTEM_NAME}. "
    "See docs/build/configuration-matrix.md for the platform plan.")
endif()

# --- The pin ----------------------------------------------------------------
# This value and .github/workflows/build-skia.yml's env SKIA_COMMIT are the same
# fact written twice. .github/scripts/check_skia_pin.py fails the build when they
# disagree, so a bump is always both files in one commit.
set(QASSIMZ_SKIA_COMMIT "04af0e74aac997044a07efeb7be7da65a815a23b" CACHE STRING
  "Pinned Skia commit; must equal env SKIA_COMMIT in .github/workflows/build-skia.yml")

get_filename_component(_qassimz_skia_repo_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(QASSIMZ_SKIA_ARTIFACT_DIR "${_qassimz_skia_repo_root}/third_party/skia-artifacts" CACHE PATH
  "Directory holding the unpacked skia-win-x64-release / skia-win-x64-debug artifacts")

set(_qassimz_skia_release_short "${QASSIMZ_SKIA_COMMIT}")
string(SUBSTRING "${QASSIMZ_SKIA_COMMIT}" 0 12 _qassimz_skia_release_short)
set(_qassimz_skia_release_tag "skia-pin-${_qassimz_skia_release_short}")

# --- Configuration -> artifact ----------------------------------------------
function(_qassimz_skia_artifact_for_config config out_var)
  if(config STREQUAL "Debug")
    set(${out_var} "skia-win-x64-debug" PARENT_SCOPE)
  else()
    set(${out_var} "skia-win-x64-release" PARENT_SCOPE)
  endif()
endfunction()

# --- The error a reader gets when the artifact is not there ------------------
function(_qassimz_skia_missing_artifact artifact reason)
  set(_dir "${QASSIMZ_SKIA_ARTIFACT_DIR}/${artifact}")
  set(_zip "${artifact}.zip")
  message(FATAL_ERROR
    "Skia artifact '${artifact}' is not usable: ${reason}\n"
    "  looked in:      ${_dir}\n"
    "  pinned commit:  ${QASSIMZ_SKIA_COMMIT}\n"
    "  release tag:    ${_qassimz_skia_release_tag}\n"
    "\n"
    "Fetch the published artifact (GitHub CLI, read access to the repo):\n"
    "  gh release download ${_qassimz_skia_release_tag} -p '${_zip}' -D \"$env:TEMP\"\n"
    "  Expand-Archive \"$env:TEMP\\${_zip}\" -DestinationPath '${QASSIMZ_SKIA_ARTIFACT_DIR}'\n"
    "\n"
    "Or build it from the pinned commit: Actions -> build-skia -> Run workflow,\n"
    "which republishes both artifacts and runs the link smoke against them.\n"
    "\n"
    "The artifact and the pin must come from the same commit: an artifact built\n"
    "from a different Skia commit is refused, not warned about.\n"
    "Full instructions: docs/build/configuration-matrix.md")
endfunction()

# --- One imported target per artifact ---------------------------------------
function(_qassimz_skia_import_target target artifact)
  set(_dir "${QASSIMZ_SKIA_ARTIFACT_DIR}/${artifact}")
  if(NOT IS_DIRECTORY "${_dir}")
    _qassimz_skia_missing_artifact("${artifact}" "the directory does not exist")
  endif()
  if(NOT EXISTS "${_dir}/lib/skia.lib")
    _qassimz_skia_missing_artifact("${artifact}" "lib/skia.lib is missing from the directory")
  endif()

  # Provenance check. The manifest is written by build-skia.yml next to the
  # library; it is how a stale artifact from an older pin is caught at
  # configure time instead of at the first unexplained crash.
  set(_manifest "${_dir}/skia-artifact.json")
  if(NOT EXISTS "${_manifest}")
    _qassimz_skia_missing_artifact("${artifact}" "skia-artifact.json (provenance manifest) is missing")
  endif()
  file(READ "${_manifest}" _manifest_json)
  string(JSON _manifest_commit ERROR_VARIABLE _json_error
    GET "${_manifest_json}" commit)
  if(_json_error)
    _qassimz_skia_missing_artifact("${artifact}" "skia-artifact.json has no readable \"commit\" field")
  endif()
  if(NOT _manifest_commit STREQUAL QASSIMZ_SKIA_COMMIT)
    _qassimz_skia_missing_artifact("${artifact}"
      "it was built from Skia ${_manifest_commit}, but the pin is ${QASSIMZ_SKIA_COMMIT}")
  endif()

  if(TARGET ${target})
    return()
  endif()
  if(NOT IS_DIRECTORY "${_dir}/include")
    _qassimz_skia_missing_artifact("${artifact}" "include/ is missing")
  endif()

  # Skia's own sources say #include "include/core/SkSurface.h", so the artifact
  # root is an include directory as well as include/ itself. gen/ holds generated
  # headers and exists only when the build generated some; an empty directory does
  # not survive zip and extraction, so listing it unconditionally makes CMake
  # reject the imported target ("includes non-existent path") for a build that
  # generated nothing. A path that is not there is not an include path, so it is
  # added only when the extracted artifact actually carries it. include/ is not
  # guarded that way on purpose: it is populated unconditionally and its absence
  # means a broken artifact, which should stop here rather than surface later as a
  # missing header.
  set(_qassimz_skia_includes "${_dir}" "${_dir}/include")
  if(IS_DIRECTORY "${_dir}/gen")
    list(APPEND _qassimz_skia_includes "${_dir}/gen")
  endif()

  add_library(${target} STATIC IMPORTED)
  set_target_properties(${target} PROPERTIES
    IMPORTED_LOCATION "${_dir}/lib/skia.lib"
    INTERFACE_INCLUDE_DIRECTORIES "${_qassimz_skia_includes}"
    # SYSTEM as well: Skia's headers are not ours, and the /analyze and
    # clang-tidy configurations must not hold them to this tree's warning bar.
    INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${_qassimz_skia_includes}")
  message(STATUS "QassimzSkia: ${target} <- ${_dir}/lib/skia.lib (commit ${QASSIMZ_SKIA_COMMIT})")
endfunction()

_qassimz_skia_import_target(Skia::win-x64-release skia-win-x64-release)
_qassimz_skia_import_target(Skia::win-x64-debug skia-win-x64-debug)

# --- The libraries each artifact needs --------------------------------------
# Skia was built with skia_use_system_* = true for every one of these, so the
# copy that satisfies its symbols is vcpkg's, the same copy qcore-text and
# qcore-image will use. Two copies of ICU, HarfBuzz or FreeType in one process
# is the ODR violation the GN arguments exist to prevent, and this list is the
# other half of that decision.
find_package(Freetype CONFIG REQUIRED)
find_package(harfbuzz CONFIG REQUIRED)
# ICU is the one port here that ships no CMake config package: vcpkg builds it with
# autotools and installs only share/icu/vcpkg-cmake-wrapper.cmake. That wrapper
# applies its library-finding fixups only when the caller's arguments carry none of
# CONFIGS/HINTS/NAMES/NO_MODULE/PATH_SUFFIXES/PATHS (it filters "${ARGS}" on exactly
# that regex at vcpkg-cmake-wrapper.cmake:3 and tests for an empty result at :4), so
# with CONFIG present it skips them and asks for a config package the port does not
# ship. This call therefore omits CONFIG on purpose and takes the module-mode path,
# where CMake's own FindICU plus the wrapper produce ICU::uc. Do not add CONFIG back
# for consistency with its neighbours: freetype, harfbuzz, png, zlib and expat are
# CMake-built ports with real config packages, ICU is not.
find_package(ICU REQUIRED COMPONENTS uc)
find_package(PNG CONFIG REQUIRED)
find_package(ZLIB CONFIG REQUIRED)
# Expat backs Skia's SVG decoding (skia_use_expat). Optional here: nothing in
# this tree renders SVG yet, and a build without it must not fail configure.
find_package(expat CONFIG QUIET)

set(_qassimz_skia_deps
  Freetype::Freetype
  harfbuzz::harfbuzz
  ICU::uc
  PNG::PNG
  ZLIB::ZLIB)
if(TARGET expat::expat)
  list(APPEND _qassimz_skia_deps expat::expat)
else()
  message(STATUS "QassimzSkia: expat target not found; SVG decoding in Skia stays unlinked")
endif()

if(WIN32)
  # Platform libraries Skia's Windows objects can reference. d3d12/dxgi/d3d11
  # come with the Windows SDK, so listing them costs nothing; Vulkan does not
  # (vulkan-1.lib needs the Vulkan SDK), so the Vulkan backend's import library
  # arrives with the RHI work in Phase 3 through QASSIMZ_SKIA_EXTRA_LINK_LIBS
  # rather than being forced on every machine today.
  list(APPEND _qassimz_skia_deps
    d3d12 dxgi d3d11 ole32 windowscodecs user32 gdi32)
endif()
set(QASSIMZ_SKIA_EXTRA_LINK_LIBS "" CACHE STRING
  "Extra libraries to link beside Skia (e.g. vulkan-1 when the Vulkan backend lands)")
if(QASSIMZ_SKIA_EXTRA_LINK_LIBS)
  list(APPEND _qassimz_skia_deps ${QASSIMZ_SKIA_EXTRA_LINK_LIBS})
endif()

foreach(_qassimz_skia_target Skia::win-x64-release Skia::win-x64-debug)
  set_target_properties(${_qassimz_skia_target} PROPERTIES
    INTERFACE_LINK_LIBRARIES "${_qassimz_skia_deps}")
endforeach()

# The single target to link. The generator expression picks the artifact that
# matches the consuming configuration, which is what makes a Debug build fail
# in CI on _ITERATOR_DEBUG_LEVEL instead of on a developer machine.
if(NOT TARGET Skia::Skia)
  add_library(Skia::Skia INTERFACE IMPORTED)
  set_target_properties(Skia::Skia PROPERTIES
    INTERFACE_LINK_LIBRARIES
      "$<$<CONFIG:Debug>:Skia::win-x64-debug>$<$<NOT:$<CONFIG:Debug>>:Skia::win-x64-release>")
endif()

message(STATUS
  "QassimzSkia: imported both artifacts from ${QASSIMZ_SKIA_ARTIFACT_DIR}; "
  "link Skia::Skia (Debug -> debug artifact, everything else -> release artifact)")
