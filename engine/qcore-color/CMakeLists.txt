# engine/qcore-color — linear-light colour grading, presets, and
# still-image encode (ORDER 64 Stages 4-7, CPU complete).
add_library(qcore-color STATIC
  src/colour_space.cpp
  src/encode.cpp
  src/evaluator.cpp
  src/preset.cpp
)

target_include_directories(qcore-color PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

target_link_libraries(qcore-color PUBLIC
  qcore-base
  qcore-image
  qcore-json
)

qassimz_configure_target(qcore-color)

if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-color-tests
    tests/test_color_pipeline.cpp
    tests/test_color_encode_e2e.cpp
    tests/test_color_preset.cpp
    tests/test_color_tolerance.cpp
  )
  target_link_libraries(qcore-color-tests PRIVATE
    qcore-color
    qcore-image
    qcore-json
    GTest::gtest
    GTest::gtest_main
  )
  target_compile_definitions(qcore-color-tests PRIVATE
    QASSIMZ_IMAGE_FIXTURES_DIR="${CMAKE_SOURCE_DIR}/engine/qcore-image/tests/fixtures"
  )
  qassimz_configure_test_target(qcore-color-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-color-tests
    DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}
    PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

  if(MSVC)
    add_test(NAME qcore-color-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-color-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-color-tests-pdb-file-exists
      PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
