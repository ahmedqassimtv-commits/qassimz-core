# APP-01/02/03 (defect sweep Commit 10) worker tests:
#  * qassimz-ipc-worker-tests — handler registration under
#    QASSIMZ_TESTING + real-process tests (env scrub, drain).
#  * qassimz-ipc-worker-prod-tests — the SAME registration TU
#    compiled WITHOUT QASSIMZ_TESTING: demo.* must be absent.
# The portable suites build on Linux too (root CMakeLists adds this
# directory there); the process tests are Windows-only.
find_package(GTest CONFIG REQUIRED)
add_executable(qassimz-ipc-worker-tests
  test_worker_demo_handlers.cpp
  test_worker_token_load.cpp
  ../src/token_load.cpp
  $<$<BOOL:${WIN32}>:test_worker_process_win32.cpp>
)
target_include_directories(qassimz-ipc-worker-tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../src)
target_link_libraries(qassimz-ipc-worker-tests PRIVATE
  qcore-ipc
  qcore-security
  GTest::gtest
  GTest::gtest_main
)
qassimz_configure_test_target(qassimz-ipc-worker-tests)
if(WIN32)
  add_dependencies(qassimz-ipc-worker-tests qassimz-ipc-worker-test)
  set_target_properties(qassimz-ipc-worker-tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
  target_include_directories(qassimz-ipc-worker-tests PRIVATE
    ${CMAKE_SOURCE_DIR}/engine/qcore-ipc/src)
endif()
include(GoogleTest)
gtest_discover_tests(qassimz-ipc-worker-tests
  DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}
  PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

add_executable(qassimz-ipc-worker-prod-tests
  test_worker_document_payload.cpp
  test_worker_prod_handlers.cpp
)
# On non-Windows the worker app directory is not added (the exes
# are Win32-only), so the production object library does not
# exist yet; define it here with the same sources and settings
# so the prod test links shipped registration code on Linux too.
if(NOT TARGET qassimz-ipc-worker-prod-objects)
  add_library(qassimz-ipc-worker-prod-objects OBJECT
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/document_payload.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/registration.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/../src/token_load.cpp)
  target_link_libraries(qassimz-ipc-worker-prod-objects PUBLIC
    qcore-image
    qcore-ipc
    qcore-json
    qcore-security
  )
  target_include_directories(qassimz-ipc-worker-prod-objects PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
  )
  qassimz_configure_target(qassimz-ipc-worker-prod-objects)
endif()
target_include_directories(qassimz-ipc-worker-prod-tests PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../src)
target_compile_definitions(qassimz-ipc-worker-prod-tests PRIVATE
  QASSIMZ_IMAGE_FIXTURES_DIR="${CMAKE_SOURCE_DIR}/engine/qcore-image/tests/fixtures"
)
target_link_libraries(qassimz-ipc-worker-prod-tests PRIVATE
  qcore-image
  qcore-ipc
  qcore-json
  # D-04: the shipped registration objects themselves, so
  # ProductionRegistrationHasNoDemoSurface exercises the code the
  # production exe links, not a header-only stand-in.
  qassimz-ipc-worker-prod-objects
  GTest::gtest
  GTest::gtest_main
)
# Deliberately NOT qassimz_configure_test_target: QASSIMZ_TESTING
# must stay undefined so the production gating is what runs.
qassimz_configure_target(qassimz-ipc-worker-prod-tests)
# This target cannot use qassimz_configure_test_target: QASSIMZ_TESTING must
# stay undefined so the production gating is what runs. It still compiles
# GoogleTest assertions, so it needs the C6326 suppression on its own.
qassimz_suppress_gtest_c6326(qassimz-ipc-worker-prod-tests)
gtest_discover_tests(qassimz-ipc-worker-prod-tests
  DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}
  PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
