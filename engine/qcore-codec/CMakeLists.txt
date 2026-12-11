# engine/qcore-codec — the media codec layer: MP4 container, H.264 video and AAC
# audio, decoding inside the worker process (never the UI thread).
#
# Item 1 of the codec plan is the dependency: FFmpeg comes from vcpkg at the
# pinned baseline in vcpkg.json, with the GPL feature the owner chose, so there
# is no manual download step and no unpinned source. This module is added only
# on Windows, beside qcore-host, because the worker that will host decoding is
# Windows-only and the vcpkg dependency is declared for Windows.
#
# The decode surface arrives in item 2; what is here now proves the link.
find_package(FFMPEG REQUIRED)

add_library(qcore-codec STATIC
  src/ffmpeg.cpp
)

target_include_directories(qcore-codec PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
  ${FFMPEG_INCLUDE_DIRS}
)

qassimz_configure_target(qcore-codec)

# PRIVATE: libav* types never reach a public header (same rule qcore-storage
# follows for sqlite3).
target_link_libraries(qcore-codec PRIVATE
  qcore-base
  ${FFMPEG_LIBRARIES}
)

# --- Tests -------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-codec-tests
    tests/test_ffmpeg.cpp
  )
  target_link_libraries(qcore-codec-tests PRIVATE
    qcore-codec
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-codec-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-codec-tests DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT} PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  if(MSVC)
    add_test(NAME qcore-codec-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-codec-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-codec-tests-pdb-file-exists PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
