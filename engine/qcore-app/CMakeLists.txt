# engine/qcore-app — QASSIMZ suite application registry, manifest validator,
# and isolated per-app path resolution (Wave 0: Suite Foundation). Pure C++20.
add_library(qcore-app STATIC
  src/app_registry.cpp
)

target_include_directories(qcore-app PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-app)

target_link_libraries(qcore-app PUBLIC
  qcore-base
  qcore-json
)

# --- Tests -------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-app-tests
    tests/test_app_registry.cpp
  )
  target_link_libraries(qcore-app-tests PRIVATE
    qcore-app
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-app-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-app-tests DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT} PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  if(MSVC)
    add_test(NAME qcore-app-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-app-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-app-tests-pdb-file-exists PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
