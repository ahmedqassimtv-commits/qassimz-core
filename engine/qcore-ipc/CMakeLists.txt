# engine/qcore-ipc — pure IPC layer (Phase 4, Step 1).
# Platform-independent: wire protocol, framing, channel FSM, auth,
# router. No Windows headers, no transport, no I/O, no sleeps; the
# Win32 Named Pipes + Job Objects transport lands in Step 2.
add_library(qcore-ipc STATIC
  src/framing.cpp
  src/channel.cpp
  src/auth.cpp
  src/router.cpp
)

target_include_directories(qcore-ipc PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-ipc)

target_link_libraries(qcore-ipc PUBLIC
  qcore-base
  qcore-logging
)

# --- Tests ------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-ipc-tests
    tests/test_ipc_protocol.cpp
    tests/test_ipc_framing.cpp
    tests/test_ipc_channel.cpp
    tests/test_ipc_auth.cpp
    tests/test_ipc_router.cpp
  )
  target_link_libraries(qcore-ipc-tests PRIVATE
    qcore-ipc
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-ipc-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-ipc-tests)
endif()
