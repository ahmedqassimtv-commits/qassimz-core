# engine/qcore-render — Mercury-class tile cache and acyclic render graph
# foundation (Stage A, portable C++20).
add_library(qcore-render STATIC
  src/render_graph.cpp
)

target_include_directories(qcore-render PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-render)

target_link_libraries(qcore-render PUBLIC
  qcore-base
)

# --- Tests -------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-render-tests
    tests/test_render_graph.cpp
  )
  target_link_libraries(qcore-render-tests PRIVATE
    qcore-render
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-render-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-render-tests DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT} PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  if(MSVC)
    add_test(NAME qcore-render-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-render-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-render-tests-pdb-file-exists PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
