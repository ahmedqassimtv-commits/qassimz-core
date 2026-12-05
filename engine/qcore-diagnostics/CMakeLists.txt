# engine/qcore-diagnostics — crash capture (Phase 2).
# Windows backend: custom in-process WER-style handler (MiniDumpWriteDump +
# DbgHelp symbol resolution). No Sentry/Crashpad dependency (owner decision,
# Phase 2). The backend sits behind the crash_backend interface so a
# Crashpad/Sentry backend can replace it later.
add_library(qcore-diagnostics STATIC
  src/diagnostics.cpp
)

target_include_directories(qcore-diagnostics PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-diagnostics)

target_link_libraries(qcore-diagnostics PUBLIC
  qcore-base
  qcore-logging
)

if(WIN32)
  # DbgHelp: MiniDumpWriteDump + SymFromAddr/SymGetLineFromAddr.
  # Psapi: GetModuleInformation (crash report module base).
  target_link_libraries(qcore-diagnostics PRIVATE Dbghelp Psapi)
endif()

# --- Tests ------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-diagnostics-tests tests/test_qcore_diagnostics.cpp)
  # Tests exercise the internal fixed-buffer crash writer and the
  # re-entrancy guard (src/crash_format.hpp) directly.
  target_include_directories(qcore-diagnostics-tests PRIVATE src)
  target_link_libraries(qcore-diagnostics-tests PRIVATE
    qcore-diagnostics
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-diagnostics-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-diagnostics-tests DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT} PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
endif()

# --- Crash-test harness -----------------------------------------------------
# Built unconditionally (all presets, including ASan/analyze/clang-tidy) so
# it is always compiled; it is RUN only by the dedicated CI crash job
# (verify_crash.ps1). It is not a GTest binary: no gtest_discover_tests.
add_executable(qcore-crash-test tools/crash-test/crash_test.cpp)
target_link_libraries(qcore-crash-test PRIVATE
  qcore-diagnostics
  qcore-security
)
qassimz_configure_target(qcore-crash-test)
# No side-by-side DLLs ship beside qcore-crash-test.exe (Instinct amendment 2).
qassimz_harden_executable(qcore-crash-test SYSTEM32_ONLY)

# --- Arabic dump-path crash test (Windows, v0.2.1) ---------------------------
# Runs the crash harness into an Arabic-named subdirectory and verifies
# the produced dump + report (the subprocess dies with the crash, so
# the wrapper asserts on files, not the exit code). Registered as a
# CTest so it runs in every Windows preset without workflow changes.
# Excluded under ASan: the ASan runtime's vectored exception handler
# intercepts the deliberate access violation and _exit(1)s before the
# unhandled-exception filter can run (CI run #66: exit 1, no dump) —
# the same reason the dedicated crash-test job runs without ASan.
if(WIN32 AND NOT QASSIMZ_ENABLE_ASAN)
  add_test(NAME diagnostics-arabic-crash-path
    COMMAND ${CMAKE_COMMAND}
      "-DEXE=$<TARGET_FILE:qcore-crash-test>"
      "-DWORKDIR=${CMAKE_CURRENT_BINARY_DIR}/arabic-crash-test"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/crash-test/verify_arabic_crash.cmake)
  set_tests_properties(diagnostics-arabic-crash-path PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
endif()

# --- PDB checks (MSVC only) -------------------------------------------------
# The crash-test dump is symbolized against the crash-test PDB, so the PDB
# must exist next to the binary (Release via /Zi + /DEBUG in
# QassimzCompiler.cmake). The diagnostics-tests PDB is checked too when
# tests are built.
if(MSVC)
  add_test(NAME qcore-crash-test-pdb-file-exists
    COMMAND ${CMAKE_COMMAND}
      "-DFILES=$<TARGET_PDB_FILE:qcore-crash-test>"
      -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
  set_tests_properties(qcore-crash-test-pdb-file-exists PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  if(QASSIMZ_BUILD_TESTS)
    add_test(NAME qcore-diagnostics-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-diagnostics-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-diagnostics-pdb-file-exists PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
