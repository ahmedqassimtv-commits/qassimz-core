# engine/qcore-security — process hardening, OS security services, and crypto
# primitives (Phase 05).
# Public headers (include/qcore/security/) are pure C++20: no windows.h, no
# DWORD/HANDLE, no vendor headers. Win32 details live in src/.
add_library(qcore-security STATIC
  src/credential_store.cpp
  src/crypto.cpp
  src/dpapi_envelope.cpp
  src/ipc_identity.cpp
  src/path_containment.cpp
  src/secret_buffer.cpp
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
  # Crypt32: CryptProtectData/CryptUnprotectData (DPAPI).
  target_link_libraries(qcore-security PRIVATE Advapi32 Bcrypt Crypt32)
endif()

# --- Tests ------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-security-tests
    tests/test_security_crypto.cpp
    tests/test_security_dpapi_cred.cpp
    tests/test_security_hardening.cpp
    tests/test_security_ipc_identity.cpp
  )
  target_link_libraries(qcore-security-tests PRIVATE
    qcore-security
    GTest::gtest
    GTest::gtest_main
  )
  if(WIN32)
    # Tests inspect DACLs directly with GetNamedSecurityInfoW / EqualSid.
    target_link_libraries(qcore-security-tests PRIVATE Advapi32)
  endif()
  qassimz_configure_test_target(qcore-security-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-security-tests)

  if(MSVC)
    add_test(NAME qcore-security-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-security-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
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
    add_test(NAME security-dll-hardening-probe-app-dir
      COMMAND qcore-security-dll-probe --app-dir)
  endif()
endif()
