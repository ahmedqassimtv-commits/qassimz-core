# engine/qcore-host — the native Windows application host (Phase 3).
# Step 2 (pure-logic core) implemented: lifecycle, security, bridge,
# recovery, diagnostics. Step 3 (WebView2 adapter + window + host wiring)
# implemented: window.cpp, webview.cpp, host.cpp completion.
add_library(qcore-host STATIC
  src/activation.cpp
  src/host.cpp
  src/host_schema.cpp
  src/storage_runtime.cpp
  src/worker_supervisor.cpp
  src/window.cpp
  src/webview.cpp
  src/first_frame_result.cpp
  src/detail/ui_asset.cpp
  src/webview_options.cpp
  src/lifecycle.cpp
  src/security.cpp
  src/bridge.cpp
  src/recovery.cpp
  src/diagnostics.cpp
)

# UNICODE/_UNICODE (PRIVATE): the Win32 resource-ID macros
# IDI_APPLICATION / IDC_ARROW are MAKEINTRESOURCE, which resolves to
# LPWSTR only when UNICODE is defined — without it they are LPSTR and
# LoadIconW/LoadCursorW in window.cpp fail with C2664 (run #29). A
# compile definition is the standard fix (no reinterpret_cast, which
# clang-tidy would flag) and applies uniformly to every qcore-host TU,
# which a #define in webview2_include.hpp could not guarantee. PRIVATE
# because the public headers never include Windows headers (isolation
# rule, §2.1). Verified: no other qcore-host TU relies on an ANSI
# variant — all other Win32 calls here are explicit W, and
# GetProcAddress is always ANSI by design.
target_compile_definitions(qcore-host PRIVATE
  UNICODE
  _UNICODE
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
  qcore-json
)

# Phase 05 security primitives (PRIVATE: the host's public
# headers forward-declare the security types they reference —
# rollback_guard / revocation_timestamp_store /
# signed_payload_request — and carry the signer thumbprint as a
# plain std::array, so consumers of qcore-host need no
# qcore-security headers. The one value type that does cross,
# secret_buffer in storage_runtime.hpp, reaches consumers via
# qcore-storage's PUBLIC link of qcore-security. The test
# target links qcore-security explicitly below.)
target_link_libraries(qcore-host PRIVATE
  qcore-security
)

# Phase 05 storage (PUBLIC: storage_runtime.hpp includes the qcore-storage
# public headers, so consumers of qcore-host see those types — Phase 06
# Step 1 storage bring-up).
target_link_libraries(qcore-host PUBLIC
  qcore-storage
)

# Phase 04 IPC (PRIVATE: worker_supervisor.hpp exposes no IPC types —
# plain-data status + result callbacks — so consumers do not need the
# IPC headers; Phase 06 Step 2 worker supervision).
target_link_libraries(qcore-host PRIVATE
  qcore-ipc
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
  # advapi32: the read-only DACL check of an existing state directory
  # (detail/state_directory.hpp) uses GetSecurityInfo and token SIDs.
  # shell32: SetCurrentProcessExplicitAppUserModelID (application
  # identity, Wave 2 item 4) + SHGetKnownFolderPath (user-data folder) —
  # used by host.cpp.
  # userenv: REG-264 creates or resolves the worker's AppContainer profile and
  # derives its SID at every start (CreateAppContainerProfile,
  # DeriveAppContainerSidFromAppContainerName).
  target_link_libraries(qcore-host PRIVATE dwmapi shell32 advapi32 ole32 userenv)
endif()

qassimz_configure_target(qcore-host)

# Test seams (D-05/D-08/D-09) are declared in host.hpp and defined
# in host.cpp under QASSIMZ_TESTING, with their state in a host.cpp
# side table so class host keeps an identical data layout in both
# test and production builds (A-01). Keep QASSIMZ_TESTING PRIVATE so
# shipped executables linking qcore-host never see test-only symbols.
if(QASSIMZ_BUILD_TESTS)
  target_compile_definitions(qcore-host PRIVATE QASSIMZ_TESTING)
endif()

# Order 52: the host consumes the build-generated worker digest
# pin. The dependency makes the pin a build prerequisite: the
# host library cannot compile before the worker was built and
# its digest pinned in this same build.
add_dependencies(qcore-host qassimz-worker-digest)
target_include_directories(qcore-host PRIVATE ${CMAKE_BINARY_DIR}/generated)
target_compile_definitions(qcore-host PRIVATE QASSIMZ_HAVE_WORKER_DIGEST=1)
if(QASSIMZ_ALLOW_UNSIGNED_WORKER)
  target_compile_definitions(qcore-host PRIVATE QASSIMZ_ALLOW_UNSIGNED_WORKER=1)
endif()

# --- Tests ------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-host-tests
  tests/test_host_activation.cpp
    tests/test_first_frame_result.cpp
    tests/test_ui_assets.cpp
    tests/test_host_bridge.cpp
    tests/test_host_security.cpp
    tests/test_host_lifecycle.cpp
    tests/test_host_recovery.cpp
    tests/test_host_webview_fake.cpp
    tests/test_host_diagnostics.cpp
    tests/test_host_identity.cpp
    tests/test_host_utf8.cpp
    tests/test_host_window_geometry.cpp
    tests/test_teardown_watchdog.cpp
    tests/test_storage_runtime.cpp
    tests/test_worker_supervisor.cpp
  )
  # The utf8 and window-geometry suites include portable detail headers
  # directly (detail/utf8.hpp, detail/window_geometry.hpp,
  # detail/window_state.hpp); src/ is visible to the TEST target only —
  # the library itself includes its detail headers by relative path.
  # The worker-manifest tests additionally include the Phase 05
  # signature test seam (test-key signing, QASSIMZ_TESTING only),
  # which reaches qcore-security's src/signature_internal.hpp —
  # same test-only arrangement as qcore-security-tests.
  target_include_directories(qcore-host-tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_SOURCE_DIR}/engine/qcore-security/tests
    ${CMAKE_SOURCE_DIR}/engine/qcore-security/src
  )
  target_link_libraries(qcore-host-tests PRIVATE
    qcore-host
    qcore-ipc
    # Explicit: the tests use qcore-security types and the
    # signature test seam directly. qcore-host links
    # qcore-security PRIVATE, so the test target names it here
    # instead of inheriting it through a public link.
    qcore-security
    GTest::gtest
    GTest::gtest_main
  )
  if(QASSIMZ_ALLOW_UNSIGNED_WORKER)
    target_compile_definitions(qcore-host-tests PRIVATE QASSIMZ_EXPECT_UNSIGNED_WORKER=1)
  else()
    target_compile_definitions(qcore-host-tests PRIVATE QASSIMZ_EXPECT_UNSIGNED_WORKER=0)
  endif()
  if(WIN32)
    # Ed25519 test vectors via signature_test_seam.hpp. The
    # unofficial-sodium target comes from the root
    # find_package (imported targets are directory-scoped;
    # run #169).
    target_link_libraries(qcore-host-tests PRIVATE
      unofficial-sodium::sodium
    )
  else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(LIBSODIUM REQUIRED IMPORTED_TARGET libsodium)
    target_link_libraries(qcore-host-tests PRIVATE PkgConfig::LIBSODIUM)
  endif()
  # The worker-supervisor tests spawn qassimz-ipc-worker.exe: it
  # must sit next to the test binary (same shared output dir as
  # the IPC tests — see engine/qcore-ipc/CMakeLists).
  set_target_properties(qcore-host-tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
  qassimz_configure_test_target(qcore-host-tests)

  # D-16: same sync as the host app — depends on every UI source
  # file and prunes stale outputs, instead of a POST_BUILD copy
  # that never re-runs on a UI edit.
  file(GLOB_RECURSE QCORE_HOST_UI_FILES CONFIGURE_DEPENDS
    ${CMAKE_SOURCE_DIR}/apps/qassimz-host/ui/*)
  add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/ui-sync.stamp
    COMMAND ${CMAKE_COMMAND}
      -DSRC=${CMAKE_SOURCE_DIR}/apps/qassimz-host/ui
      -DDST=$<TARGET_FILE_DIR:qcore-host-tests>/ui
      -P ${CMAKE_SOURCE_DIR}/cmake/sync_ui.cmake
    COMMAND ${CMAKE_COMMAND} -E touch
      ${CMAKE_CURRENT_BINARY_DIR}/ui-sync.stamp
    DEPENDS ${QCORE_HOST_UI_FILES}
      ${CMAKE_SOURCE_DIR}/cmake/sync_ui.cmake
    COMMENT "Syncing proof UI next to qcore-host-tests"
    VERBATIM)
  add_custom_target(qcore-host-tests-ui ALL
    DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/ui-sync.stamp)
  add_dependencies(qcore-host-tests-ui qcore-host-tests)

  include(GoogleTest)
  # Per-test TIMEOUT: a hung test (e.g. a shutdown that never ends
  # run()'s loop) must fail by name in minutes, not burn the CI job's
  # whole time limit the way run #130 did (6h, four Windows jobs).
  gtest_discover_tests(qcore-host-tests
    DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}
    PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

  # Two-process activation handoff holder (ORDER 54 Stage 1 PR 1),
  # following the qcore-storage-lock-holder pattern: the test launches
  # it through the QCORE_ACTIVATION_HOLDER_PATH compile definition.
  add_executable(qcore-host-activation-holder tests/activation_holder.cpp)
  qassimz_configure_test_target(qcore-host-activation-holder)
  target_link_libraries(qcore-host-activation-holder PRIVATE
    qcore-host
  )
  target_compile_definitions(qcore-host-tests PRIVATE
    QCORE_ACTIVATION_HOLDER_PATH="$<TARGET_FILE:qcore-host-activation-holder>"
    # Where the teardown tests record the measured webview close duration. The
    # gate reads it from the directory of the JUnit report, which is the build
    # root, so the path is baked in here rather than passed through the
    # environment (std::getenv is C4996 under this tree's warnings-as-errors).
    # A gtest property would have been the natural place for it, but ctest's
    # --output-junit drops gtest properties: measured on a two-test binary, the
    # gtest XML carries <properties> and the junit ctest writes has none.
    QCORE_TEARDOWN_CLOSE_OUTPUT="${CMAKE_BINARY_DIR}/teardown-close.txt"
  )
  add_dependencies(qcore-host-tests qcore-host-activation-holder)

  # Startup-hop probe (REG-249): a standalone binary, because ctest captures a
  # standalone test's stdout intact in the JUnit report while the same lines
  # printed from the shared gtest binary arrive truncated around a hundred
  # characters - which cuts off the elapsed_ms and step_ms the lines exist to
  # carry (run 49039843047). The probe starts forty-eight hosts in a row,
  # cycling four conditions - serial, a second host starting before the measured
  # one, a second host starting after it, and a CPU burner instead of a host -
  # and prints each start's request-to-completion numbers, the six raw hops of
  # the first start, and a distribution line per condition. One number per CI run
  # cannot say whether a step is ever slow, and one contended arm cannot say
  # whether the cause is a second host or plain load.
  add_executable(qcore-host-hop-probe tests/hop_probe_main.cpp)
  set_target_properties(qcore-host-hop-probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
  qassimz_configure_test_target(qcore-host-hop-probe)
  target_link_libraries(qcore-host-hop-probe PRIVATE
    qcore-host
    qcore-security
    # advapi32: the probe reads the installed WebView2 runtime version from the
    # registry before falling back to the install directory, because a slow
    # start's meaning depends on which runtime was installed at the time. The
    # WebView2 SDK stays PRIVATE to qcore-host (its public headers never include
    # WebView2/COM), so the loader's own version call is not available here.
    advapi32
  )
  # Where the probe writes its report. The gate reads hop-probe.txt from the
  # directory of the JUnit report, which is the build root, so the path is
  # baked in here rather than passed through the environment.
  target_compile_definitions(qcore-host-hop-probe PRIVATE
    QCORE_HOP_PROBE_OUTPUT="${CMAKE_BINARY_DIR}/hop-probe.txt")
  add_test(NAME qcore-host-hop-probe COMMAND qcore-host-hop-probe)
  # Serial: a host start next to another WebView2 process is the contention
  # this probe is meant to report, not to suffer.
  set_tests_properties(qcore-host-hop-probe PROPERTIES
    TIMEOUT ${QASSIMZ_TEST_TIMEOUT}
    RUN_SERIAL TRUE
  )

  if(MSVC)
    # PDBs must exist next to the test binary (Debug produces them by
    # default; Release via /Zi + /DEBUG in QassimzCompiler.cmake).
    add_test(NAME qcore-host-tests-pdb-files-exist
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-host-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-host-tests-pdb-files-exist PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
