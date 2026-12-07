# engine/qcore-logging — structured, async, redacting logger (Phase 2).
add_library(qcore-logging STATIC
  src/logging.cpp
  src/memory_monitor.cpp
)

target_include_directories(qcore-logging PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-logging)

target_link_libraries(qcore-logging PUBLIC qcore-base)

if(WIN32)
  # Psapi: GetProcessMemoryInfo (memory monitor).
  target_link_libraries(qcore-logging PRIVATE Psapi)
endif()

# --- Tests ------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  target_compile_definitions(qcore-logging PRIVATE QASSIMZ_TESTING)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-logging-tests tests/test_qcore_logging.cpp)
  target_link_libraries(qcore-logging-tests PRIVATE
    qcore-logging
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-logging-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-logging-tests DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT} PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

  if(MSVC)
    # PDB must exist next to the test binary (Debug by default;
    # Release via /Zi + /DEBUG in QassimzCompiler.cmake).
    add_test(NAME qcore-logging-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-logging-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-logging-pdb-file-exists PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
