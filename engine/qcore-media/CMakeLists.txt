# engine/qcore-media — the time base and a validated frame descriptor
# (ORDER 65 item 1 / Stage B, layer L3).
#
# Portable: no Win32 path, no codec, no GPU, no file I/O, no JSON. The only
# dependency is qcore-base, which is the layer below it; nothing in this module
# may include a module above L1 (docs/QCORE_LAYERS.md).
add_library(qcore-media STATIC
  src/time.cpp
  src/frame.cpp
  src/yuv_convert.cpp
)

target_include_directories(qcore-media PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-media)

target_link_libraries(qcore-media PUBLIC qcore-base)

# --- Tests -------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-media-tests
    tests/test_media_time.cpp
    tests/test_media_frame.cpp
    tests/test_media_yuv.cpp
  )
  target_link_libraries(qcore-media-tests PRIVATE
    qcore-media
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-media-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-media-tests
    DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}
    PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

  if(MSVC)
    add_test(NAME qcore-media-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-media-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-media-tests-pdb-file-exists
      PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
