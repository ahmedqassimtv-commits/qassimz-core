# qcore-codec: portable metadata validation; Windows-only FFmpeg build probe.
add_library(qcore-codec STATIC src/stream.cpp)

target_include_directories(qcore-codec PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-codec)
target_link_libraries(qcore-codec PUBLIC qcore-base)

if(WIN32)
  find_package(FFMPEG REQUIRED)
  target_sources(qcore-codec PRIVATE src/ffmpeg.cpp)
  # Treat FFmpeg as a system dependency; no vendor type enters our public headers.
  target_include_directories(qcore-codec SYSTEM PRIVATE ${FFMPEG_INCLUDE_DIRS})
  target_link_libraries(qcore-codec PRIVATE ${FFMPEG_LIBRARIES})
endif()

# --- Tests -------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-codec-tests tests/test_codec_stream.cpp)
  target_link_libraries(qcore-codec-tests PRIVATE
    qcore-codec
    GTest::gtest
    GTest::gtest_main
  )
  if(WIN32)
    target_sources(qcore-codec-tests PRIVATE tests/test_ffmpeg.cpp)
    # EnumProcessModules: the test proves FFmpeg is a loaded module and not
    # code inside the executable, which is the half of the LGPL position that
    # can be checked at run time.
    target_link_libraries(qcore-codec-tests PRIVATE Psapi)
  endif()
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
