# apps/qassimz-ipc-worker — the standalone IPC worker
# (Phase 4, Step 2). Windows only: it speaks Named Pipes to a host.
# Console subsystem (wmain, no WinMain — MSVC picks wmainCRTStartup
# automatically for a console app that defines wmain).
#
# D-04: two executables from the same sources.
#  * qassimz-ipc-worker      — the shipping worker. QASSIMZ_TESTING
#    is never defined for it, in any configuration: no demo.*
#    handlers, no QASSIMZ_WORKER_TEST_MODE fault modes.
#  * qassimz-ipc-worker-test — the test worker: demo.* handlers
#    and the QASSIMZ_WORKER_TEST_MODE fault modes. Spawned by
#    tests only.
# Behaviour never switches on the QASSIMZ_BUILD_TESTS option; the
# define lives on the test target alone.
# The runtime probe uses explicit first-use loading, not regular imports.
# Keep SYSTEM32_ONLY for the worker's ordinary import table.
find_package(FFMPEG REQUIRED)
set(_worker_codec_dlls "")
foreach(_component IN ITEMS avutil swresample avcodec avformat swscale)
  string(REGEX MATCH "^[0-9]+" _major "${FFMPEG_lib${_component}_VERSION}")
  if(_major STREQUAL "")
    message(FATAL_ERROR "No FFmpeg ABI version found for ${_component}")
  endif()
  string(APPEND _worker_codec_dlls "L\"${_component}-${_major}.dll\", ")
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/qassimz_worker_codec_names.hpp"
  CONTENT "#pragma once\nnamespace qassimz::worker::detail {\ninline constexpr const wchar_t* kWorkerCodecDlls[] = {${_worker_codec_dlls}};\n}\n")

# REG-267: pin the packaged codec DLLs by SHA-256. The closure rule (which
# DLLs the package stages) lives once, in the staging script; it is asked for
# the list here and the header below is compiled into the worker. A build that
# cannot produce a list still builds, but the worker then carries no pin, says
# so at startup, and the packaging step refuses to ship it.
set(QASSIMZ_CODEC_PIN_LIST "" CACHE FILEPATH
  "Codec pin list (one '<name> <sha256>' line per staged DLL). Empty: generate it with the staging script.")
set(QASSIMZ_CODEC_PIN_HEADER ${CMAKE_BINARY_DIR}/generated/qassimz_codec_digests.h)
file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/generated)
if(NOT QASSIMZ_CODEC_PIN_LIST AND WIN32)
  find_program(QASSIMZ_PWSH NAMES pwsh)
  if(QASSIMZ_PWSH AND DEFINED VCPKG_INSTALLED_DIR AND DEFINED VCPKG_TARGET_TRIPLET)
    set(_codec_pin_list ${CMAKE_BINARY_DIR}/generated/codec-pin.txt)
    set(_codec_vcpkg_bin "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin")
    execute_process(
      COMMAND ${QASSIMZ_PWSH} -NoProfile -File
              ${CMAKE_SOURCE_DIR}/.github/scripts/stage_worker_ffmpeg.ps1
              -EmitPinList -VcpkgBin "${_codec_vcpkg_bin}"
              -Output "${_codec_pin_list}"
      RESULT_VARIABLE _codec_pin_result
      OUTPUT_VARIABLE _codec_pin_stdout
      ERROR_VARIABLE _codec_pin_stderr)
    if(_codec_pin_result EQUAL 0)
      set(QASSIMZ_CODEC_PIN_LIST "${_codec_pin_list}")
    else()
      message(WARNING
        "codec pin list could not be generated (${_codec_pin_result}); this build carries no codec pin: ${_codec_pin_stderr}")
    endif()
  else()
    message(WARNING
      "codec pin list needs pwsh and a vcpkg tree; this build carries no codec pin")
  endif()
endif()
execute_process(
  COMMAND ${CMAKE_COMMAND}
          -DPIN_LIST=${QASSIMZ_CODEC_PIN_LIST}
          -DOUTPUT_HEADER=${QASSIMZ_CODEC_PIN_HEADER}
          -P ${CMAKE_SOURCE_DIR}/cmake/WriteCodecPinHeader.cmake
  RESULT_VARIABLE _codec_pin_header_result)
if(NOT _codec_pin_header_result EQUAL 0)
  message(FATAL_ERROR "WriteCodecPinHeader failed (${_codec_pin_header_result})")
endif()

add_executable(qassimz-ipc-worker src/main.cpp src/codec_runtime_win32.cpp src/first_frame_win32.cpp)
target_include_directories(qassimz-ipc-worker SYSTEM PRIVATE ${FFMPEG_INCLUDE_DIRS})
target_compile_definitions(qassimz-ipc-worker PRIVATE QASSIMZ_PACKAGED_CODEC_PROBE)
target_include_directories(qassimz-ipc-worker PRIVATE
  ${CMAKE_CURRENT_BINARY_DIR}
  ${CMAKE_BINARY_DIR}/generated)
add_executable(qassimz-ipc-worker-test
  src/main.cpp
  src/document_payload.cpp
  src/registration.cpp
  src/token_load.cpp
)

foreach(worker_target qassimz-ipc-worker qassimz-ipc-worker-test)
  target_link_libraries(${worker_target} PRIVATE
    qcore-image
    qcore-ipc
    qcore-json
    qcore-security
  )
  # The worker uses the ipc detail helpers (hex token decode, env
  # reading) — the ipc src dir is a PRIVATE include dir for this
  # app only, never a public header path.
  target_include_directories(${worker_target} PRIVATE
    ${CMAKE_SOURCE_DIR}/engine/qcore-ipc/src
  )
  # The transport tests spawn the test worker: it must sit next
  # to the test binary (same shared output dir — see
  # engine/qcore-ipc/CMakeLists) and be built before the tests run.
  set_target_properties(${worker_target} PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
  qassimz_configure_target(${worker_target})
  # No codec DLLs use the ordinary startup import search
  # (Instinct amendment 2).
  qassimz_harden_executable(${worker_target} SYSTEM32_ONLY)
endforeach()


set_target_properties(qassimz-ipc-worker-test PROPERTIES
  OUTPUT_NAME qassimz-ipc-worker-test)
target_compile_definitions(qassimz-ipc-worker-test PRIVATE QASSIMZ_TESTING)

# Order 52: content pin for the shipping worker. The generated
# header carries the SHA-256 of the worker executable built in
# this same build; the custom command depends on the worker
# target's output, so any rebuild of the worker regenerates the
# pin, and qcore-host (which consumes the header) cannot build
# before the pin exists. A build that produces a worker without
# regenerating the pin cannot happen: the header is a build
# output of the worker target itself.
set(QASSIMZ_WORKER_DIGEST_HEADER
    ${CMAKE_BINARY_DIR}/generated/qassimz_worker_digest.h)
# Configure-time placeholder so clang-tidy / IDE parses (which run
# on the compile database without build outputs) can resolve the
# include. The custom command below overwrites it with the real
# digest as part of the worker build, and qcore-host depends on
# that target, so no compiled artifact can carry the placeholder:
# the placeholder is written only when the header does not exist
# yet, i.e. before the first worker build in this build tree.
if(NOT EXISTS ${QASSIMZ_WORKER_DIGEST_HEADER})
  file(MAKE_DIRECTORY ${CMAKE_BINARY_DIR}/generated)
  file(WRITE ${QASSIMZ_WORKER_DIGEST_HEADER}
"// Configure-time placeholder — overwritten by the worker build\n// (cmake/WriteWorkerDigestHeader.cmake) before qcore-host\n// compiles. Never present in a built artifact.\n#pragma once\n\n#include <array>\n#include <cstdint>\n\nnamespace qcore::host::detail {\n\ninline constexpr std::array<std::uint8_t, 32> kPinnedWorkerDigest{};\ninline constexpr const char* kPinnedWorkerDigestHex =\n    \"0000000000000000000000000000000000000000000000000000000000000000\";\n\n}  // namespace qcore::host::detail\n")
endif()
add_custom_command(
  OUTPUT ${QASSIMZ_WORKER_DIGEST_HEADER}
  COMMAND ${CMAKE_COMMAND}
          -DWORKER_EXE=$<TARGET_FILE:qassimz-ipc-worker>
          -DOUTPUT_HEADER=${QASSIMZ_WORKER_DIGEST_HEADER}
          -P ${CMAKE_SOURCE_DIR}/cmake/WriteWorkerDigestHeader.cmake
  DEPENDS qassimz-ipc-worker
          ${CMAKE_SOURCE_DIR}/cmake/WriteWorkerDigestHeader.cmake
  COMMENT "Pinning worker SHA-256 (Order 52)"
  VERBATIM)
add_custom_target(qassimz-worker-digest
  DEPENDS ${QASSIMZ_WORKER_DIGEST_HEADER})

# The production registration TU as its own object library
# (D-04): qassimz-ipc-worker links it, and
# qassimz-ipc-worker-prod-tests links the same objects, so the
# production test exercises the shipped registration code rather
# than a header-only stand-in. Compiled without QASSIMZ_TESTING.
add_library(qassimz-ipc-worker-prod-objects OBJECT
  src/document_payload.cpp
  src/registration.cpp
  src/token_load.cpp
)
target_link_libraries(qassimz-ipc-worker-prod-objects PUBLIC
  qcore-image
  qcore-ipc
  qcore-json
  qcore-security
)
target_include_directories(qassimz-ipc-worker-prod-objects PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}/src
)
qassimz_configure_target(qassimz-ipc-worker-prod-objects)
target_link_libraries(qassimz-ipc-worker PRIVATE
  qassimz-ipc-worker-prod-objects
)

if(TARGET qcore-ipc-tests)
  add_dependencies(qcore-ipc-tests qassimz-ipc-worker-test)
endif()
# The host worker-supervisor tests spawn the test worker too
# (Phase 06 Step 2).
if(TARGET qcore-host-tests)
  add_dependencies(qcore-host-tests qassimz-ipc-worker-test)
endif()

if(QASSIMZ_BUILD_TESTS)
  add_subdirectory(tests)
endif()
