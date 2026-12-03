# engine/qcore-storage — atomic storage, settings, cache, SQLite
# (Phase 05 PR 3+). Public headers (include/qcore/storage/) are pure C++20:
# no windows.h, no vendor headers. Win32 details live in src/.
add_library(qcore-storage STATIC
  src/atomic_file.cpp
  src/instance_lock.cpp
  src/recovery_journal.cpp
  src/settings_store.cpp
  src/cache.cpp
  $<$<BOOL:${WIN32}>:src/io_backend_win32.cpp>
  $<$<NOT:$<BOOL:${WIN32}>>:src/io_backend_posix.cpp>
)

target_include_directories(qcore-storage PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-storage)

target_link_libraries(qcore-storage PUBLIC
  qcore-base
  qcore-logging
  qcore-security
  qcore-json
)

# --- Tests ------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-storage-tests
    tests/test_storage_atomic_file.cpp
    tests/test_storage_lock_journal.cpp
    tests/test_storage_settings.cpp
    tests/test_storage_cache.cpp
  )
  # Tests drive the internal I/O seam (src/io_backend.hpp) through the fake
  # in tests/io_backend_fake.hpp — no test hooks in production headers.
  target_include_directories(qcore-storage-tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
  )
  target_link_libraries(qcore-storage-tests PRIVATE
    qcore-storage
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-storage-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-storage-tests DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT})

  if(MSVC)
    add_test(NAME qcore-storage-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-storage-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
  endif()
endif()
