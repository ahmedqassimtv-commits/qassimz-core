# engine/qcore-security — process hardening, OS security services, and crypto
# primitives (Phase 05).
# Public headers (include/qcore/security/) are pure C++20: no windows.h, no
# DWORD/HANDLE, no vendor headers. Win32 details live in src/.
add_library(qcore-security STATIC
  src/authenticode.cpp
  src/codec_pin.cpp
  src/credential_store.cpp
  src/crypto.cpp
  src/dpapi_envelope.cpp
  src/ipc_identity.cpp
  src/path_containment.cpp
  src/revocation.cpp
  src/secret_buffer.cpp
  src/signature.cpp
  $<$<BOOL:${WIN32}>:src/authenticode_win32.cpp>
  $<$<NOT:$<BOOL:${WIN32}>>:src/authenticode_stub.cpp>
  $<$<BOOL:${WIN32}>:src/credential_store_win32.cpp>
  $<$<NOT:$<BOOL:${WIN32}>>:src/credential_store_stub.cpp>
  $<$<BOOL:${WIN32}>:src/crypto_win32.cpp>
  $<$<NOT:$<BOOL:${WIN32}>>:src/crypto_portable.cpp>
  $<$<BOOL:${WIN32}>:src/dpapi_win32.cpp>
  $<$<NOT:$<BOOL:${WIN32}>>:src/dpapi_stub.cpp>
  $<$<BOOL:${WIN32}>:src/process_hardening_win32.cpp>
  $<$<NOT:$<BOOL:${WIN32}>>:src/process_hardening_stub.cpp>
  $<$<BOOL:${WIN32}>:src/ipc_identity_win32.cpp>
  $<$<NOT:$<BOOL:${WIN32}>>:src/ipc_identity_stub.cpp>
)

target_include_directories(qcore-security PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-security)

target_link_libraries(qcore-security PUBLIC
  qcore-base
  qcore-logging
)

if(WIN32)
  # Advapi32: ACLs, token SIDs, CredWriteW/ReadW/DeleteW.
  # Bcrypt: CNG SHA-256.
  # Crypt32: CryptProtectData/CryptUnprotectData (DPAPI), cert structs.
  # Wintrust: WinVerifyTrust, WTHelper* (Authenticode).
  # unofficial-sodium::sodium: Ed25519 (decision D1).
  target_link_libraries(qcore-security PRIVATE
    Advapi32
    Bcrypt
    Crypt32
    Wintrust
    unofficial-sodium::sodium
  )
else()
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(LIBSODIUM REQUIRED IMPORTED_TARGET libsodium)
  target_link_libraries(qcore-security PRIVATE PkgConfig::LIBSODIUM)
endif()

# --- Tests ------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-security-tests
    tests/test_security_authenticode.cpp
    tests/test_security_codec_pin.cpp
    tests/test_security_crypto.cpp
    tests/test_security_dpapi_cred.cpp
    tests/test_security_hardening.cpp
    tests/test_security_ipc_identity.cpp
    tests/test_security_revocation.cpp
    tests/test_security_secret_leak.cpp
    tests/test_security_signature.cpp
  )
  # Test-only seam (signature_test_seam.hpp) accesses src/signature_internal.hpp
  # without exposing any test key override in public headers.
  target_include_directories(qcore-security-tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
  )
  target_link_libraries(qcore-security-tests PRIVATE
    qcore-security
    qcore-diagnostics
    GTest::gtest
    GTest::gtest_main
  )
  if(WIN32)
    # Tests inspect DACLs directly (Advapi32) and sign Ed25519 test vectors
    # via signature_test_seam.hpp (unofficial-sodium).
    target_link_libraries(qcore-security-tests PRIVATE
      Advapi32
      unofficial-sodium::sodium
    )
  else()
    target_link_libraries(qcore-security-tests PRIVATE PkgConfig::LIBSODIUM)
  endif()
  qassimz_configure_test_target(qcore-security-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-security-tests DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT} PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

  if(MSVC)
    add_test(NAME qcore-security-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-security-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-security-tests-pdb-file-exists PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()

  if(WIN32)
    add_executable(qcore-security-dll-probe
      tests/dll_hardening_probe.cpp
    )
    target_link_libraries(qcore-security-dll-probe PRIVATE qcore-security)
    qassimz_configure_test_target(qcore-security-dll-probe)
    qassimz_harden_executable(qcore-security-dll-probe SYSTEM32_ONLY)
    add_test(NAME security-dll-hardening-probe
      COMMAND qcore-security-dll-probe)
    set_tests_properties(security-dll-hardening-probe PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
    add_test(NAME security-dll-hardening-probe-app-dir
      COMMAND qcore-security-dll-probe --app-dir)
    set_tests_properties(security-dll-hardening-probe-app-dir PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

    # APPLICATION_DIR (0xA00) side-by-side load probe: a separate target
    # linked SYSTEM32_AND_APP_DIR (the probe above is SYSTEM32_ONLY and
    # cannot prove the 0xA00 path). Positive: DLL beside the exe loads
    # by bare name after harden_dll_loading(system32_and_application_dir).
    # Negative control: exe copy without the DLL beside it, DLL present
    # only in the CWD — the bare-name load must fail.
    add_library(qcore-probe-dll SHARED
      tests/probe_dll.cpp
    )
    set_target_properties(qcore-probe-dll PROPERTIES
      OUTPUT_NAME qcore_probe_dll)
    qassimz_configure_test_target(qcore-probe-dll)

    add_executable(qcore-security-appdir-probe
      tests/appdir_dll_probe.cpp
    )
    target_link_libraries(qcore-security-appdir-probe PRIVATE qcore-security)
    qassimz_configure_test_target(qcore-security-appdir-probe)
    qassimz_harden_executable(qcore-security-appdir-probe
      SYSTEM32_AND_APP_DIR)
    add_custom_command(TARGET qcore-security-appdir-probe POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:qcore-probe-dll>
        $<TARGET_FILE_DIR:qcore-security-appdir-probe>)
    add_test(NAME security-appdir-dll-load
      COMMAND qcore-security-appdir-probe)
    set_tests_properties(security-appdir-dll-load PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

    set(_appdir_neg_exe_dir ${CMAKE_CURRENT_BINARY_DIR}/appdir-negative/exe)
    set(_appdir_neg_cwd_dir ${CMAKE_CURRENT_BINARY_DIR}/appdir-negative/cwd)
    add_custom_command(TARGET qcore-security-appdir-probe POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory ${_appdir_neg_exe_dir}
      COMMAND ${CMAKE_COMMAND} -E make_directory ${_appdir_neg_cwd_dir}
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:qcore-security-appdir-probe> ${_appdir_neg_exe_dir}/
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:qcore-probe-dll> ${_appdir_neg_cwd_dir}/)
    add_test(NAME security-appdir-dll-load-negative
      COMMAND ${_appdir_neg_exe_dir}/qcore-security-appdir-probe.exe
        --expect-fail
      WORKING_DIRECTORY ${_appdir_neg_cwd_dir})
    set_tests_properties(security-appdir-dll-load-negative PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

    # GAP-01: subdirectory decision — APPLICATION_DIR is the exe
    # directory only; a DLL in <exe-dir>\probe-sub\ must NOT load
    # by bare name.
    set(_appdir_sub_exe_dir ${CMAKE_CURRENT_BINARY_DIR}/appdir-subdir/exe)
    add_custom_command(TARGET qcore-security-appdir-probe POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E make_directory
        ${_appdir_sub_exe_dir}/probe-sub
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:qcore-security-appdir-probe> ${_appdir_sub_exe_dir}/
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:qcore-probe-dll> ${_appdir_sub_exe_dir}/probe-sub/)
    add_test(NAME security-appdir-dll-load-subdir-negative
      COMMAND ${_appdir_sub_exe_dir}/qcore-security-appdir-probe.exe
        --expect-fail-subdir
      WORKING_DIRECTORY ${_appdir_sub_exe_dir})
    set_tests_properties(security-appdir-dll-load-subdir-negative PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

    # Phase 06 Step 4 (4.3b): delay-load + forwarded-export DLL
    # under the hardened search order. The delay-loaded import is
    # a property of the DLL image (/DELAYLOAD:user32.dll), bound
    # on first use; the forwarded export goes through the
    # loader's forwarder path. MSVC-only linker features.
    if(MSVC)
      add_library(qcore-probe-dll-delayload SHARED
        tests/probe_dll_delayload.cpp
        tests/probe_dll_delayload.def
      )
      set_target_properties(qcore-probe-dll-delayload PROPERTIES
        OUTPUT_NAME qcore_probe_delayload)
      target_link_options(qcore-probe-dll-delayload PRIVATE
        /DELAYLOAD:user32.dll)
      target_link_libraries(qcore-probe-dll-delayload PRIVATE delayimp)
      qassimz_configure_test_target(qcore-probe-dll-delayload)
      add_custom_command(TARGET qcore-security-appdir-probe POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
          $<TARGET_FILE:qcore-probe-dll-delayload>
          $<TARGET_FILE_DIR:qcore-security-appdir-probe>)
      add_test(NAME security-appdir-dll-load-delayload
        COMMAND qcore-security-appdir-probe --delayload)
      set_tests_properties(security-appdir-dll-load-delayload PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

      set(_delayload_neg_exe_dir ${CMAKE_CURRENT_BINARY_DIR}/delayload-negative/exe)
      set(_delayload_neg_cwd_dir ${CMAKE_CURRENT_BINARY_DIR}/delayload-negative/cwd)
      add_custom_command(TARGET qcore-security-appdir-probe POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory ${_delayload_neg_exe_dir}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${_delayload_neg_cwd_dir}
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
          $<TARGET_FILE:qcore-security-appdir-probe> ${_delayload_neg_exe_dir}/
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
          $<TARGET_FILE:qcore-probe-dll-delayload> ${_delayload_neg_cwd_dir}/)
      add_test(NAME security-appdir-dll-load-delayload-negative
        COMMAND ${_delayload_neg_exe_dir}/qcore-security-appdir-probe.exe
          --delayload-expect-fail
        WORKING_DIRECTORY ${_delayload_neg_cwd_dir})
      set_tests_properties(security-appdir-dll-load-delayload-negative PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
    endif()

    # Phase 06 Step 4 (4.1/4.2): standard-user-only tests. The
    # target is built ALWAYS so CI compiles these files (uncompiled
    # code is not coverage); only the CTest registration is gated
    # by QASSIMZ_STANDARD_USER_TESTS, because hosted runners are
    # administrators and each test fails loudly when elevated.
    add_executable(qcore-security-standard-user-tests
      tests/test_credential_manager_standard_user.cpp
      tests/test_appdir_dll_standard_user.cpp
    )
    target_link_libraries(qcore-security-standard-user-tests PRIVATE
      qcore-security
      GTest::gtest
      GTest::gtest_main
    )
    qassimz_configure_test_target(qcore-security-standard-user-tests)
    qassimz_harden_executable(qcore-security-standard-user-tests
      SYSTEM32_AND_APP_DIR)
    add_custom_command(TARGET qcore-security-standard-user-tests POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_FILE:qcore-probe-dll>
        $<TARGET_FILE_DIR:qcore-security-standard-user-tests>)
    if(QASSIMZ_STANDARD_USER_TESTS)
      add_test(NAME security-standard-user
        COMMAND qcore-security-standard-user-tests)
      set_tests_properties(security-standard-user PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
    endif()

    # Amendment 4: crash-dump secret-leak canary probe (built in all presets;
    # CTest excluded under ASan because ASan's vectored handler intercepts the
    # deliberate AV before the crash filter runs, matching
    # diagnostics-arabic-crash-path).
    add_executable(qcore-security-secret-canary
      tests/secret_leak_crash_probe.cpp
    )
    target_link_libraries(qcore-security-secret-canary PRIVATE
      qcore-security
      qcore-diagnostics
    )
    qassimz_configure_test_target(qcore-security-secret-canary)
    qassimz_harden_executable(qcore-security-secret-canary SYSTEM32_ONLY)
    if(NOT QASSIMZ_ENABLE_ASAN)
      add_test(NAME security-secret-leak-dump-canary
        COMMAND ${CMAKE_COMMAND}
          "-DEXE=$<TARGET_FILE:qcore-security-secret-canary>"
          "-DWORKDIR=${CMAKE_CURRENT_BINARY_DIR}/secret-canary-crash"
          -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/verify_secret_leak_dump.cmake)
      set_tests_properties(security-secret-leak-dump-canary PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
    endif()
  endif()
endif()
