# engine/qcore-vector — Illustrator/AGM-class 2D Bezier vector paths,
# shape primitives, bounding boxes, and SVG path serialization (Stage A).
# Pure C++20 portable library.
add_library(qcore-vector STATIC
  src/vector_path.cpp
)

target_include_directories(qcore-vector PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-vector)

target_link_libraries(qcore-vector PUBLIC
  qcore-base
)

# --- Tests -------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-vector-tests
    tests/test_vector_path.cpp
  )
  target_link_libraries(qcore-vector-tests PRIVATE
    qcore-vector
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-vector-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-vector-tests DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT} PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  if(MSVC)
    add_test(NAME qcore-vector-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-vector-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-vector-tests-pdb-file-exists PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
