# engine/qcore-gpu — portable GPU hardware abstraction and budgeted CPU
# reference backend (Mercury-class GPU layer Stage A). Pure C++20.
add_library(qcore-gpu STATIC
  src/gpu_device.cpp
)

target_include_directories(qcore-gpu PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-gpu)

target_link_libraries(qcore-gpu PUBLIC
  qcore-base
)

# --- Tests -------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-gpu-tests
    tests/test_gpu_device.cpp
  )
  target_link_libraries(qcore-gpu-tests PRIVATE
    qcore-gpu
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-gpu-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-gpu-tests DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT} PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  if(MSVC)
    add_test(NAME qcore-gpu-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-gpu-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-gpu-tests-pdb-file-exists PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
