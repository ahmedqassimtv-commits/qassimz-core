# engine/qcore-project — the typed property model: properties, keyframe tracks,
# objects, and the two reference kinds over them (ORDER 65 item 2 / Stage C,
# layer L3).
#
# Portable: no file I/O, no JSON, no UI, no Win32 path. It builds on
# qcore-media for the one time base (a keyframe position is a media tick) and
# on qcore-base for result and error. Nothing above L1 is included.
add_library(qcore-project STATIC
  src/class_id.cpp
  src/property.cpp
  src/keyframe.cpp
  src/object.cpp
)

target_include_directories(qcore-project PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-project)

target_link_libraries(qcore-project PUBLIC
  qcore-base
  qcore-media
)

# --- Tests -------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-project-tests
    tests/test_project_class_id.cpp
    tests/test_project_property.cpp
    tests/test_project_keyframe.cpp
    tests/test_project_object.cpp
  )
  target_link_libraries(qcore-project-tests PRIVATE
    qcore-project
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-project-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-project-tests
    DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}
    PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

  if(MSVC)
    add_test(NAME qcore-project-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-project-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-project-tests-pdb-file-exists
      PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
