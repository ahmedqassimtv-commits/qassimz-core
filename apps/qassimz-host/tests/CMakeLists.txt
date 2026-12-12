# APP-04/APP-05 (defect sweep Commit 10): host path resolution +
# single-instance lock tests. The logic under test is portable
# (host_paths.hpp + qcore-storage's lock), so this directory is
# added on Linux too (root CMakeLists) — the WIN32 host exe itself
# stays Windows-only.
find_package(GTest CONFIG REQUIRED)
add_executable(qassimz-host-tests
  test_app_state.cpp
  test_host_paths.cpp
  test_crash_notice.cpp
  test_command_line.cpp
  test_single_instance_handoff.cpp
  test_protocol_url.cpp
  test_association_router.cpp
  test_document_open.cpp
  test_selftest.cpp
  ../src/app_state.cpp
  test_recent_projects.cpp
  ../src/association_win32.cpp
  ../src/crash_notice.cpp
  ../src/command_line.cpp
  ../src/document_open.cpp
  ../src/document_router.cpp
  ../src/protocol_url.cpp
  ../src/recent_projects.cpp
  ../src/recent_projects_bridge.cpp
  ../src/selftest.cpp
  ../src/single_instance_handoff.cpp
)
target_include_directories(qassimz-host-tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../src
  ${CMAKE_SOURCE_DIR}/engine/qcore-host/include
)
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
  # ORDER 54 Stage 1 PR 2/4: activation records, no-reparse open, HKCU registry.
  target_link_libraries(qassimz-host-tests PRIVATE
    qcore-host
    qcore-security
    advapi32
    shell32
  )
else()
  # On Linux qcore-host is not built; compile portable activation.cpp
  # directly (same pattern as engine/qcore-host/tests/CMakeLists.txt).
  # bridge.cpp and security.cpp are portable too (pure protocol and pure
  # state machine, no Win32), so the app.get_state dispatch test runs here
  # against the real bridge instead of a stand-in; host_schema.cpp is
  # portable for the same reason, so the recent-project suite drives the
  # real migration and the real table on Linux instead of a copy of the SQL.
  target_sources(qassimz-host-tests PRIVATE
    ${CMAKE_SOURCE_DIR}/engine/qcore-host/src/activation.cpp
    ${CMAKE_SOURCE_DIR}/engine/qcore-host/src/bridge.cpp
    ${CMAKE_SOURCE_DIR}/engine/qcore-host/src/host_schema.cpp
    ${CMAKE_SOURCE_DIR}/engine/qcore-host/src/security.cpp
  )
  target_link_libraries(qassimz-host-tests PRIVATE
    qcore-base
    qcore-json
    qcore-logging
  )
endif()
qassimz_configure_test_target(qassimz-host-tests)
include(GoogleTest)
gtest_discover_tests(qassimz-host-tests
  DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}
  PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

if(WIN32)
  # Two-process single-instance handoff probe (ORDER 54 Stage 1 PR 2/4),
  # following the qcore-host-activation-holder pattern.
  add_executable(qassimz-host-handoff-probe WIN32
    handoff_probe.cpp
    ../src/command_line.cpp
    ../src/protocol_url.cpp
    ../src/single_instance_handoff.cpp
  )
  target_include_directories(qassimz-host-handoff-probe PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
  )
  target_link_libraries(qassimz-host-handoff-probe PRIVATE
    qcore-host
    qcore-security
    qcore-storage
    shell32
  )
  qassimz_configure_test_target(qassimz-host-handoff-probe)
  target_compile_definitions(qassimz-host-tests PRIVATE
    QCORE_HANDOFF_PROBE_PATH="$<TARGET_FILE:qassimz-host-handoff-probe>"
  )
  add_dependencies(qassimz-host-tests qassimz-host-handoff-probe)
endif()
