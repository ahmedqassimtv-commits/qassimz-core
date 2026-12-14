# Portable activation test suite (ORDER 54, Stage 1, PR 1).
#
# qcore-host itself is Windows-only (Win32 + WebView2), but the
# activation record implementation is portable: on Linux this suite
# compiles ../src/activation.cpp directly, the same pattern the apps'
# portable suites use (CI-02). On Windows the same test file runs
# inside qcore-host-tests instead, where the _WIN32-guarded tests
# execute; this directory is only added on non-Windows platforms
# (root CMakeLists).
find_package(GTest CONFIG REQUIRED)
add_executable(qcore-host-activation-tests
  test_host_activation.cpp
  test_first_frame_result.cpp
  test_ui_assets.cpp
  ../src/first_frame_result.cpp
  ../src/detail/ui_asset.cpp
  ../src/activation.cpp
)
target_include_directories(qcore-host-activation-tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../include
  ${CMAKE_CURRENT_SOURCE_DIR}/../src
)
target_link_libraries(qcore-host-activation-tests PRIVATE
  qcore-base
  qcore-json
  qcore-logging
  qcore-storage
  GTest::gtest
  GTest::gtest_main
)
qassimz_configure_test_target(qcore-host-activation-tests)
include(GoogleTest)
gtest_discover_tests(qcore-host-activation-tests
  DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}
  PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
