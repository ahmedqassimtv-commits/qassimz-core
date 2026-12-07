# engine/qcore-storage — atomic storage, settings, cache, SQLite
# (Phase 05 PR 3+). Public headers (include/qcore/storage/) are pure C++20:
# no windows.h, no vendor headers. Win32 details live in src/.
add_library(qcore-storage STATIC
  src/atomic_file.cpp
  src/instance_lock.cpp
  src/recovery_journal.cpp
  src/settings_store.cpp
  src/cache.cpp
  src/database.cpp
  src/rollback_store.cpp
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

# SQLite (D6: core features only — vcpkg.json disables default features, so
# no FTS5/RTREE). Linked PRIVATE: sqlite3 types never reach public headers.
find_package(unofficial-sqlite3 CONFIG REQUIRED)
target_link_libraries(qcore-storage PRIVATE unofficial::sqlite3::sqlite3)

# --- Tests ------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-storage-tests
    tests/test_storage_atomic_file.cpp
    tests/test_storage_sleep_timing.cpp
    tests/test_storage_lock_journal.cpp
    tests/test_storage_settings.cpp
    tests/test_storage_cache.cpp
    tests/test_storage_database.cpp
    tests/test_storage_rollback_store.cpp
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

  # Two-process lock test helper: a real second process holding the
  # instance lock (Phase 06 Step 4). Same-process re-acquire cannot
  # prove cross-process exclusion.
  add_executable(qcore-storage-lock-holder
    tests/lock_holder.cpp
  )
  target_link_libraries(qcore-storage-lock-holder PRIVATE qcore-storage)
  target_include_directories(qcore-storage-lock-holder PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
  )
  qassimz_configure_test_target(qcore-storage-lock-holder)
  target_compile_definitions(qcore-storage-tests PRIVATE
    QCORE_LOCK_HOLDER_PATH="$<TARGET_FILE:qcore-storage-lock-holder>")
  add_dependencies(qcore-storage-tests qcore-storage-lock-holder)

  include(GoogleTest)
  gtest_discover_tests(qcore-storage-tests DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT} PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

  if(MSVC)
    add_test(NAME qcore-storage-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-storage-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-storage-tests-pdb-file-exists PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
