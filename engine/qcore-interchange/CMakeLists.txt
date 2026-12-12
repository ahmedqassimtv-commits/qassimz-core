# engine/qcore-interchange — integer-tick timeline interchange and project
# readers/writers (XMEML, OTIO, FCPXML, EDL CMX 3600, .fcproj, .prproj).
add_library(qcore-interchange STATIC
  src/xml_dom.cpp
  src/xmeml_fcpxml.cpp
  src/otio_edl_fcproj.cpp
  src/qdproj.cpp
  src/prproj.cpp
  src/evaluator.cpp
  src/media_availability.cpp
  src/timeline_edits.cpp
)

target_include_directories(qcore-interchange PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

find_package(ZLIB REQUIRED)

target_link_libraries(qcore-interchange
  PUBLIC
    qcore-base
    qcore-json
    # model.hpp re-exports qcore::media::kTicksPerSecond (ORDER 65 item 1), so
    # the include is part of this module's public surface.
    qcore-media
    # ORDER 65 §4.4 item 3: the .prproj reader produces qcore-project objects,
    # so the model types are part of this module's public surface. Same-layer
    # edge named by the order; nothing here includes qcore-doc.
    qcore-project
  PRIVATE
    ZLIB::ZLIB
)

qassimz_configure_target(qcore-interchange)

if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-interchange-tests
    tests/test_interchange_xmeml_fcpxml.cpp
    tests/test_interchange_otio_edl_fcproj.cpp
    tests/test_interchange_qdproj.cpp
    tests/test_interchange_prproj.cpp
    tests/test_interchange_constructs.cpp
    tests/test_interchange_prproj_model.cpp
    tests/test_interchange_evaluator.cpp
    tests/test_interchange_timeline_edits.cpp
  )
  target_link_libraries(qcore-interchange-tests PRIVATE
    qcore-interchange
    GTest::gtest
    GTest::gtest_main
  )
  target_compile_definitions(qcore-interchange-tests PRIVATE
    QASSIMZ_INTERCHANGE_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
  )
  qassimz_configure_test_target(qcore-interchange-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-interchange-tests
    DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}
    PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

  if(MSVC)
    add_test(NAME qcore-interchange-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-interchange-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-interchange-tests-pdb-file-exists
      PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
