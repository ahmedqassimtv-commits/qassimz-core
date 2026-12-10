# engine/qcore-text — the text engine: styles, glyphs, shaped runs and
# lines (ORDER 68 Stage A, layer L3).
#
# Portable: no font is opened, no shaping engine is linked and no pixel is
# produced in Stage A. The dependencies are qcore-base and qcore-image
# headers only; Stage B adds the approved FreeType and HarfBuzz
# dependencies, statically linked.
add_library(qcore-text STATIC
  src/line.cpp
  src/shape.cpp
  src/style.cpp
)

target_include_directories(qcore-text PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-text)

target_link_libraries(qcore-text PUBLIC qcore-base qcore-image)

# --- Tests -------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-text-tests
    tests/test_text_errors.cpp
    tests/test_text_glyph.cpp
    tests/test_text_line.cpp
    tests/test_text_shape.cpp
    tests/test_text_shaped_run.cpp
    tests/test_text_style.cpp
  )
  target_link_libraries(qcore-text-tests PRIVATE
    qcore-text
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-text-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-text-tests
    DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}
    PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

  if(MSVC)
    add_test(NAME qcore-text-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-text-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-text-tests-pdb-file-exists
      PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
