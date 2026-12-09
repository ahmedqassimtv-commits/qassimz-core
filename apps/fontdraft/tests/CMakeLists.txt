# FontDraft bridge payloads (ORDER 66, Stage B): portable, so this
# directory is added on Linux too (root CMakeLists) - the WIN32 app
# itself stays Windows-only, exactly like apps/qassimz-host/tests.
find_package(GTest CONFIG REQUIRED)
add_executable(fontdraft-tests
  test_fonts_bridge.cpp
  test_fonts_activation.cpp
  test_ui_staging.cpp
  ../src/fonts_bridge.cpp
  ../src/fonts_activation.cpp
  ../src/ui_staging.cpp
)
target_include_directories(fontdraft-tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../src
)
# The tests read the real published index fixture the engine suites use,
# so a payload that only works on a hand-written document fails here.
target_compile_definitions(fontdraft-tests PRIVATE
  FONTDRAFT_FIXTURE_PATH="${CMAKE_SOURCE_DIR}/engine/qcore-fonts/tests/fixtures/index.json"
)
target_link_libraries(fontdraft-tests PRIVATE
  qcore-fonts
  qcore-json
  # ui_staging verifies every copied asset with SHA-256 (portable
  # implementation on Linux, CNG on Windows).
  qcore-security
  GTest::gtest
  GTest::gtest_main
)
qassimz_configure_test_target(fontdraft-tests)
include(GoogleTest)
gtest_discover_tests(fontdraft-tests
  DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}
  PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
