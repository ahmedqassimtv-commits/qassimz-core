# engine/qcore-ipc — pure IPC layer (Phase 4, Steps 1+2).
# Platform-independent: wire protocol, framing, channel FSM, auth,
# router. Step 2 adds the Windows-only Named Pipes transport +
# Job Objects process management (src/transport_win32.cpp,
# src/process_win32.cpp) and the demo worker app (apps/).
add_library(qcore-ipc STATIC
  src/framing.cpp
  src/channel.cpp
  src/auth.cpp
  src/router.cpp
  $<$<BOOL:${WIN32}>:src/transport_win32.cpp>
  $<$<BOOL:${WIN32}>:src/process_win32.cpp>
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

# Phase 05 PR 1: constant_time_equal (auth.cpp) + pipe client PID/SID
# verification (transport_win32.cpp).
target_link_libraries(qcore-ipc PRIVATE
  qcore-security
)

if(WIN32)
  # BCryptGenRandom (CNG token source) + SetEntriesInAclW (pipe DACL).
  target_link_libraries(qcore-ipc PRIVATE
    Bcrypt
    Advapi32
  )
endif()

# --- Tests ------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-ipc-tests
    tests/test_ipc_protocol.cpp
    tests/test_first_frame_ipc.cpp
    tests/test_ipc_framing.cpp
    tests/test_ipc_channel.cpp
    tests/test_ipc_auth.cpp
    tests/test_ipc_router.cpp
    tests/test_ipc_framing_fuzz.cpp
    $<$<BOOL:${WIN32}>:tests/test_ipc_transport_win32.cpp>
  )
  target_link_libraries(qcore-ipc-tests PRIVATE
    qcore-ipc
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-ipc-tests)

  if(WIN32)
    # The transport tests spawn the demo worker exe: it must sit next
    # to the test binary. Both targets share one output dir (the
    # default CMake layout puts them in different per-target dirs;
    # a global output dir is NOT used — ci.yml references the
    # crash-test exe by its default path). The build dependency
    # (worker built before the tests run) lives in the worker's own
    # CMakeLists — the worker target does not exist yet at this point
    # in the configure order.
    set_target_properties(qcore-ipc-tests PROPERTIES
      RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
    # The Win32 transport test uses the ipc detail helpers
    # (hex_encode, wide_to_utf8) — the ipc src dir is visible to
    # this TU only.
    set_source_files_properties(tests/test_ipc_transport_win32.cpp
      PROPERTIES INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/src)
  endif()

  include(GoogleTest)
  gtest_discover_tests(qcore-ipc-tests DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT} PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
endif()
