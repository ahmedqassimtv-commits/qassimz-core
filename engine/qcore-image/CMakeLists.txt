# engine/qcore-image — the image pipeline: pixel formats, colour
# management, and the portable ICC reader (ORDER 55 Part 2, PR 1).
# Portable C++20; the Win32 backends (WIC, ICM) arrive in later PRs of
# the part. Dependency direction base <- logging <- image (rule 32).
add_library(qcore-image STATIC
  src/colour.cpp
  src/pixel.cpp
)

target_include_directories(qcore-image PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-image)

target_link_libraries(qcore-image PUBLIC
  qcore-base
  qcore-logging
)

# --- Tests ------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-image-tests
    tests/fuzz_icc_profile.cpp
    tests/test_image_colour.cpp
    tests/test_image_icc.cpp
    tests/test_image_pixel.cpp
  )
  target_link_libraries(qcore-image-tests PRIVATE
    qcore-image
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-image-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-image-tests DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT} PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

  if(MSVC)
    add_test(NAME qcore-image-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-image-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-image-tests-pdb-file-exists PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
