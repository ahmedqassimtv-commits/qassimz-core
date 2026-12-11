# engine/qcore-livelink — QASSIMZ Live Link (Adobe Dynamic Link equivalent):
# cross-app live asset/composition session registry, revision invalidation,
# and bounded shared-memory frame handoff descriptors (Stage A). Pure C++20.
add_library(qcore-livelink STATIC
  src/livelink_session.cpp
)

target_include_directories(qcore-livelink PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-livelink)

target_link_libraries(qcore-livelink PUBLIC
  qcore-base
)

# --- Tests -------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-livelink-tests
    tests/test_livelink_session.cpp
  )
  target_link_libraries(qcore-livelink-tests PRIVATE
    qcore-livelink
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-livelink-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-livelink-tests DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT} PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  if(MSVC)
    add_test(NAME qcore-livelink-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-livelink-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-livelink-tests-pdb-file-exists PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
