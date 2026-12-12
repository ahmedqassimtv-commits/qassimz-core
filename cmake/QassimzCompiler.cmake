# QASSIMZ compiler helpers — used by every engine target.
# Kept deliberately small: warnings, MSVC /analyze, ASan, clang-tidy wiring.

# clang-tidy wiring (must run before any target is created; the root
# CMakeLists includes this module before add_subdirectory).
if(QASSIMZ_ENABLE_CLANG_TIDY)
  # An explicit path wins (CI passes the pinned LLVM's clang-tidy via
  # -DQASSIMZ_CLANG_TIDY_EXE); otherwise resolve from PATH (local builds).
  if(NOT DEFINED QASSIMZ_CLANG_TIDY_EXE)
    find_program(QASSIMZ_CLANG_TIDY_EXE NAMES clang-tidy REQUIRED)
  elseif(NOT EXISTS "${QASSIMZ_CLANG_TIDY_EXE}")
    message(FATAL_ERROR "QASSIMZ_CLANG_TIDY_EXE does not exist: ${QASSIMZ_CLANG_TIDY_EXE}")
  endif()
  # --extra-arg=/EHsc: the crash filter's try/catch needs exceptions
  # enabled in clang-tidy's parse, but the /EHsc already present in the
  # MSVC compile command does not take effect there (runs #10/#11:
  # "cannot use 'try' with exceptions disabled"). --extra-arg passes the
  # flag straight through to clang-tidy's own invocation. NOTE: use the
  # clang-cl form /EHsc here — the GNU form -fexceptions is unknown to
  # clang-cl and fails the tidy build with "unknown argument ignored in
  # clang-cl: '-fexceptions'" (run #12).
  # CROSS-REFERENCE (changed-files tidy): --extra-arg=/EHsc is duplicated
  # on purpose in .github/actions/clang-tidy-changed/run.ps1, which
  # invokes clang-tidy directly per changed file (no build, so this
  # CMAKE_CXX_CLANG_TIDY value is never used there). Both places must
  # keep the flag, or the two modes analyse with different settings.
  set(CMAKE_CXX_CLANG_TIDY
      "${QASSIMZ_CLANG_TIDY_EXE};--extra-arg=/EHsc" CACHE STRING
      "clang-tidy command used for every C++ target" FORCE)
  message(STATUS "clang-tidy enabled: ${QASSIMZ_CLANG_TIDY_EXE}")
endif()

# Applies the project-wide compiler settings to one target.
function(qassimz_configure_target target)
  if(MSVC)
    # /W4: high warnings, /WX: warnings are errors (defect sweep
    # Commit 0, CI-05). The baseline tree compiles warning-free at /W4
    # (run #119: zero "warning C" lines in the /analyze job, which
    # compiles the full tree with /W4 + /analyze), so /WX only locks
    # that state in. /permissive-: standards-conforming mode.
    # /EHsc: normal C++ exceptions (SPEC absolute rule 8).
    # /Zc:__cplusplus: MSVC reports __cplusplus as 199711L by default;
    # this flag makes it report the real standard (202002L for C++20),
    # which qcore::cxx_standard() and its test rely on (run #2 proved
    # the failure without it: 199711 vs 202002).
    target_compile_options(${target} PRIVATE /W4 /WX /permissive- /EHsc /Zc:__cplusplus)
    # NOMINMAX + WIN32_LEAN_AND_MEAN for every Windows target (Phase 2,
    # run #7 fix): windows.h defines min/max macros that break
    # std::min/std::max (logging.cpp:184, error C2589 on every job).
    # The .cpp files also define them behind #ifndef guards (see
    # diagnostics.cpp / logging.cpp / memory_monitor.cpp / crash_test.cpp),
    # so no C4005 redefinition warning can appear even with /WX.
    target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    # PDBs in Release too (Phase 2): Debug and RelWithDebInfo already
    # produce them via CMake defaults; Release needs /Zi + /DEBUG
    # explicitly, so a crash dump can always be symbolized against the
    # matching PDB.
    target_compile_options(${target} PRIVATE $<$<CONFIG:Release>:/Zi>)
    target_link_options(${target} PRIVATE $<$<CONFIG:Release>:/DEBUG>)
    if(NOT QASSIMZ_ENABLE_ASAN)
      # Control Flow Guard + CET (defect sweep Commit 1, CI-05):
      # /guard:cf instruments indirect calls (compile) and builds the
      # CFG target table (link); /CETCOMPAT marks the image CET
      # shadow-stack compatible. Skipped under ASan: the MSVC ASan
      # runtime DLL is not CFG-instrumented, so CFG checks on indirect
      # calls into it can fail process startup — the same documented
      # ASan exception family as /DEPENDENTLOADFLAG (CI-04).
      target_compile_options(${target} PRIVATE /guard:cf)
      target_link_options(${target} PRIVATE /guard:cf /CETCOMPAT)
    endif()
    if(QASSIMZ_ENABLE_MSVC_ANALYZE)
      # /analyze:external-: analyse our code only, not vcpkg/system headers.
      target_compile_options(${target} PRIVATE /analyze /analyze:external-)
    endif()
    if(QASSIMZ_ENABLE_ASAN)
      target_compile_options(${target} PRIVATE /fsanitize=address)
      target_link_options(${target} PRIVATE /fsanitize=address)
    endif()
  else()
    # F-06: warnings are fatal here too, matching MSVC /WX. The
    # Linux legs previously collected warnings and passed, which
    # is how F-01/F-02 stayed invisible.
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    if(QASSIMZ_ENABLE_ASAN)
      # CI-02: the Linux ASan preset runs ASan+UBSan (GCC supports
      # both; MSVC has no UBSan, so the Windows branch stays ASan).
      target_compile_options(${target} PRIVATE -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer)
      target_link_options(${target} PRIVATE -fsanitize=address,undefined)
    endif()
    if(QASSIMZ_ENABLE_TSAN)
      # E0.6: the only mechanism in this project that turns "the race is gone"
      # into a fact rather than an absence of symptoms. It cannot coexist with
      # ASan in one binary, so the presets are mutually exclusive and the guard
      # below refuses the combination rather than producing a build that
      # silently drops one of them.
      if(QASSIMZ_ENABLE_ASAN)
        message(FATAL_ERROR "QASSIMZ_ENABLE_TSAN and QASSIMZ_ENABLE_ASAN cannot both be ON")
      endif()
      target_compile_options(${target} PRIVATE -fsanitize=thread -fno-omit-frame-pointer)
      target_link_options(${target} PRIVATE -fsanitize=thread)
    endif()
  endif()
endfunction()

# Disables MSVC /analyze C6326 for one target; see docs/CI_GUARDRAILS.md section 15.
# GoogleTest's GTEST_AMBIGUOUS_ELSE_BLOCKER_ expands to
# "switch (0) case 0: default:" in every EXPECT_*/ASSERT_* assertion
# (gtest/internal/gtest-port.h:711). MSVC /analyze reports that expansion as
# warning C6326 (potential comparison of a constant with another constant),
# and /analyze:external- cannot suppress it because the expansion happens
# inside the test .cpp, not in an external header. This is the single place
# the suppression is defined: qassimz_configure_test_target calls it for every
# test target, and test targets that must not receive QASSIMZ_TESTING call it
# directly. Scope: test targets only; never libraries, never globally, never
# in CMakePresets.json, never per file. See docs/CI_GUARDRAILS.md section 15.
function(qassimz_suppress_gtest_c6326 target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /wd6326)
  endif()
endfunction()

# Same settings as qassimz_configure_target, plus the QASSIMZ_TESTING
# definition for test targets.
function(qassimz_configure_test_target target)
  qassimz_configure_target(${target})
  # Test-only seams in public headers (e.g. channel::set_next_id_for_test)
  # are visible only under QASSIMZ_TESTING, defined for test targets
  # alone so the shipped library surface never carries them (PR D).
  target_compile_definitions(${target} PRIVATE QASSIMZ_TESTING)
  # GoogleTest's C6326 false positive under /analyze: defined once, in the helper.
  qassimz_suppress_gtest_c6326(${target})
  # REG-200: shared test-support headers (tests/support/). One include path for every
  # test target, so a helper shared by several modules lives in one file
  # instead of being copied into each module's tests directory.
  target_include_directories(${target} PRIVATE
    ${CMAKE_SOURCE_DIR}/tests/support
  )
endfunction()

# Hardens OS import-table DLL search order on Windows executables (Phase 05
# PR 1, Instinct GO amendments 1+2).
#   SYSTEM32_ONLY        -> /DEPENDENTLOADFLAG:0x800
#                           (LOAD_LIBRARY_SEARCH_SYSTEM32)
#   SYSTEM32_AND_APP_DIR -> /DEPENDENTLOADFLAG:0xA00
#                           (LOAD_LIBRARY_SEARCH_SYSTEM32 |
#                            LOAD_LIBRARY_SEARCH_APPLICATION_DIR)
# Skipped under QASSIMZ_ENABLE_ASAN: MSVC ASan links the dynamic runtime DLL
# (clang_rt.asan_dynamic-x86_64.dll) which lives on PATH in the VS toolset
# rather than System32 or the app output directory; restricting the OS loader
# under ASan would fail process startup with STATUS_DLL_NOT_FOUND.
function(qassimz_harden_executable target scope)
  if(MSVC AND NOT QASSIMZ_ENABLE_ASAN)
    if(scope STREQUAL "SYSTEM32_ONLY")
      target_link_options(${target} PRIVATE /DEPENDENTLOADFLAG:0x800)
    elseif(scope STREQUAL "SYSTEM32_AND_APP_DIR")
      target_link_options(${target} PRIVATE /DEPENDENTLOADFLAG:0xA00)
    else()
      message(FATAL_ERROR "Unknown qassimz_harden_executable scope: ${scope}")
    endif()
  endif()
endfunction()
