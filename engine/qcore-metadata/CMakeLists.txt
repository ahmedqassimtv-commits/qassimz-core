# engine/qcore-metadata — Adobe XMP-class unified metadata store shared across
# all QASSIMZ applications (ratings, color labels, keywords, namespaced XMP
# properties, and deterministic JSON serialization). Pure C++20.
add_library(qcore-metadata STATIC
  src/xmp_store.cpp
)

target_include_directories(qcore-metadata PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-metadata)

target_link_libraries(qcore-metadata PUBLIC
  qcore-base
  qcore-json
)

# --- Tests -------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-metadata-tests
    tests/test_xmp_store.cpp
  )
  target_link_libraries(qcore-metadata-tests PRIVATE
    qcore-metadata
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-metadata-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-metadata-tests DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT} PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  if(MSVC)
    add_test(NAME qcore-metadata-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-metadata-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-metadata-tests-pdb-file-exists PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
