# apps/qassimz-ipc-worker — the standalone IPC demo worker
# (Phase 4, Step 2). Windows only: it speaks Named Pipes to a host.
# Console subsystem (wmain, no WinMain — MSVC picks wmainCRTStartup
# automatically for a console app that defines wmain).
add_executable(qassimz-ipc-worker
  src/main.cpp
)

target_link_libraries(qassimz-ipc-worker PRIVATE
  qcore-ipc
  qcore-security
)

# The worker uses the ipc detail helpers (hex token decode, env
# reading) — the ipc src dir is a PRIVATE include dir for this app
# only, never a public header path.
target_include_directories(qassimz-ipc-worker PRIVATE
  ${CMAKE_SOURCE_DIR}/engine/qcore-ipc/src
)

# The transport tests spawn this exe: it must sit next to the test
# binary (same shared output dir — see engine/qcore-ipc/CMakeLists)
# and be built before the tests run.
set_target_properties(qassimz-ipc-worker PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
if(TARGET qcore-ipc-tests)
  add_dependencies(qcore-ipc-tests qassimz-ipc-worker)
endif()

qassimz_configure_target(qassimz-ipc-worker)

# APP-01 (defect sweep Commit 10): demo.* handlers are testing-only.
# Test builds define QASSIMZ_TESTING for the worker so the transport
# tests can drive demo.echo/demo.delay/demo.shutdown; production
# builds (QASSIMZ_BUILD_TESTS=OFF) ship a worker with no demo
# handlers at all.
if(QASSIMZ_BUILD_TESTS)
  target_compile_definitions(qassimz-ipc-worker PRIVATE QASSIMZ_TESTING)
endif()
# No side-by-side DLLs ship beside qassimz-ipc-worker.exe (Instinct amendment 2).
qassimz_harden_executable(qassimz-ipc-worker SYSTEM32_ONLY)

# APP-01/02/03 (defect sweep Commit 10) worker tests:
#  * qassimz-ipc-worker-tests — handler registration under
#    QASSIMZ_TESTING + real-process tests (env scrub, drain).
#  * qassimz-ipc-worker-prod-tests — the SAME registration TU
#    compiled WITHOUT QASSIMZ_TESTING: demo.* must be absent.
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)
  add_executable(qassimz-ipc-worker-tests
    tests/test_worker_demo_handlers.cpp
    $<$<BOOL:${WIN32}>:tests/test_worker_process_win32.cpp>
  )
  target_include_directories(qassimz-ipc-worker-tests PRIVATE src)
  target_link_libraries(qassimz-ipc-worker-tests PRIVATE
    qcore-ipc
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qassimz-ipc-worker-tests)
  add_dependencies(qassimz-ipc-worker-tests qassimz-ipc-worker)
  include(GoogleTest)
  gtest_discover_tests(qassimz-ipc-worker-tests
    DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT})

  add_executable(qassimz-ipc-worker-prod-tests
    tests/test_worker_prod_handlers.cpp
  )
  target_include_directories(qassimz-ipc-worker-prod-tests PRIVATE src)
  target_link_libraries(qassimz-ipc-worker-prod-tests PRIVATE
    qcore-ipc
    GTest::gtest
    GTest::gtest_main
  )
  # Deliberately NOT qassimz_configure_test_target: QASSIMZ_TESTING
  # must stay undefined so the production gating is what runs.
  qassimz_configure_target(qassimz-ipc-worker-prod-tests)
  gtest_discover_tests(qassimz-ipc-worker-prod-tests
    DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT})
endif()
