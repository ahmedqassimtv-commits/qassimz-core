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
  target_link_libraries(qcore-diagnostics-tests PRIVATE
    qcore-diagnostics
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-diagnostics-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-diagnostics-tests)
endif()

# --- Crash-test harness -----------------------------------------------------
# Built unconditionally (all presets, including ASan/analyze/clang-tidy) so
# it is always compiled; it is RUN only by the dedicated CI crash job
# (verify_crash.ps1). It is not a GTest binary: no gtest_discover_tests.
add_executable(qcore-crash-test tools/crash-test/crash_test.cpp)
target_link_libraries(qcore-crash-test PRIVATE qcore-diagnostics)
qassimz_configure_target(qcore-crash-test)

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
  if(QASSIMZ_BUILD_TESTS)
    add_test(NAME qcore-diagnostics-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-diagnostics-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
  endif()
endif()
