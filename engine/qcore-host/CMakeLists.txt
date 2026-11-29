# engine/qcore-host — the native Windows application host (Phase 3).
# Step 2 (pure-logic core) implemented: lifecycle, security, bridge,
# recovery, diagnostics. Step 3 next (WebView2 adapter + window + host
# wiring: window.cpp, webview.cpp, host.cpp completion).
add_library(qcore-host STATIC
  src/host.cpp
  src/lifecycle.cpp
  src/security.cpp
  src/bridge.cpp
  src/recovery.cpp
  src/diagnostics.cpp
)

target_include_directories(qcore-host PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

# Phase 02 libraries (PUBLIC: the host's public contracts use qcore types).
target_link_libraries(qcore-host PUBLIC
  qcore-base
  qcore-logging
  qcore-diagnostics
)

# WebView2 SDK (vcpkg port `webview2` 1.0.4370.26 at the pinned baseline;
# pulls WIL automatically). PRIVATE: the adapter's implementation needs it,
# but the public headers never include WebView2/COM (isolation rule, §2.1).
find_package(unofficial-webview2 CONFIG REQUIRED)
target_link_libraries(qcore-host PRIVATE
  unofficial::webview2::webview2
)

if(WIN32)
  # dwmapi: DWMWA_USE_IMMERSIVE_DARK_MODE (dark title bar, best-effort) —
  # used by window.cpp from Step 3 onward.
  target_link_libraries(qcore-host PRIVATE dwmapi)
endif()

qassimz_configure_target(qcore-host)

# --- Tests ------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-host-tests
    tests/test_host_bridge.cpp
    tests/test_host_security.cpp
    tests/test_host_lifecycle.cpp
    tests/test_host_recovery.cpp
    tests/test_host_webview_fake.cpp
    tests/test_host_diagnostics.cpp
  )
  target_link_libraries(qcore-host-tests PRIVATE
    qcore-host
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-host-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-host-tests)

  if(MSVC)
    # PDBs must exist next to the test binary (Debug produces them by
    # default; Release via /Zi + /DEBUG in QassimzCompiler.cmake).
    add_test(NAME qcore-host-tests-pdb-files-exist
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-host-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
  endif()
endif()
