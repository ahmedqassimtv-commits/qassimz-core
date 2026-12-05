# engine/qcore-json — strict JSON value/parser/serializer shared by the
# host bridge and storage settings (Phase 05 PR 3). Pure C++20.
add_library(qcore-json STATIC
  src/json.cpp
)

target_include_directories(qcore-json PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-json)

target_link_libraries(qcore-json PUBLIC
  qcore-base
)

# --- Tests ------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-json-tests
    tests/test_json.cpp
  )
  target_link_libraries(qcore-json-tests PRIVATE
    qcore-json
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-json-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-json-tests DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT} PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

  if(MSVC)
    add_test(NAME qcore-json-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-json-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-json-tests-pdb-file-exists PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
