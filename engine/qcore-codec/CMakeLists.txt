# qcore-codec — QCore-owned container/codec boundary (Stage A).
# This stage defines and validates demuxer metadata only. No FFmpeg headers,
# symbols, binaries, or runtime dependency enter the core at this boundary.
add_library(qcore-codec STATIC
  src/stream.cpp
)

target_include_directories(qcore-codec PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-codec)
target_link_libraries(qcore-codec PUBLIC qcore-base qcore-media qcore-video qcore-audio)

if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)
  add_executable(qcore-codec-tests tests/test_codec_stream.cpp)
  target_link_libraries(qcore-codec-tests PRIVATE
    qcore-codec
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-codec-tests)
  include(GoogleTest)
  gtest_discover_tests(qcore-codec-tests
    DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}
    PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  if(MSVC)
    add_test(NAME qcore-codec-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-codec-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-codec-tests-pdb-file-exists
      PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
