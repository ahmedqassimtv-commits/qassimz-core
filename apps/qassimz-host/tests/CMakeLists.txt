# APP-04/APP-05 (defect sweep Commit 10): host path resolution +
# single-instance lock tests. The logic under test is portable
# (host_paths.hpp + qcore-storage's lock), so this directory is
# added on Linux too (root CMakeLists) — the WIN32 host exe itself
# stays Windows-only.
find_package(GTest CONFIG REQUIRED)
add_executable(qassimz-host-tests
  test_host_paths.cpp
  test_crash_notice.cpp
  ../src/crash_notice.cpp
)
target_include_directories(qassimz-host-tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../src)
target_link_libraries(qassimz-host-tests PRIVATE
  qcore-storage
  # crash_notice.hpp reads the dump prefix from the diagnostics
  # options struct, so the test target needs its headers.
  qcore-diagnostics
  GTest::gtest
  GTest::gtest_main
)
if(WIN32)
  # D-15: SHGetKnownFolderPath in host_paths + the env-redirect test.
  target_link_libraries(qassimz-host-tests PRIVATE shell32)
endif()
qassimz_configure_test_target(qassimz-host-tests)
include(GoogleTest)
gtest_discover_tests(qassimz-host-tests
  DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}
  PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
