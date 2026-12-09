# engine/qcore-plugin — the plugin boundary.
#
# ORDER 66 Stage 1 puts the After Effects effect adapter here: a static reader
# for the PE export table, the resource directory and the RT_VERSION resource,
# plus the module's own localization table. It loads nothing, calls no entry
# point and executes no Adobe code. No Adobe header, SDK file or binary is part
# of this target or its tests (ORDER 66 section 8).
add_library(qcore-plugin STATIC
  src/module.cpp
  src/pe_image.cpp
  src/pipl.cpp
)

target_include_directories(qcore-plugin PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-plugin)

target_link_libraries(qcore-plugin PUBLIC
  qcore-base
)

# --- Tests ------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-plugin-aex-tests
    tests/test_aex_describe.cpp
    tests/test_aex_pe.cpp
    tests/test_aex_pipl.cpp
  )
  target_link_libraries(qcore-plugin-aex-tests PRIVATE
    qcore-plugin
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-plugin-aex-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-plugin-aex-tests
    DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}
    PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

  # ORDER 66 section 9 G3: the fixture tests are a target CI never configures,
  # and their source is compiled in every preset as an object library so it
  # cannot rot while no fixture is present. There is no GTEST_SKIP anywhere:
  # when the fixture directory is empty, CMake registers no test at all and
  # says so in the configure log.
  set(QASSIMZ_AEX_FIXTURES_DIR "${CMAKE_SOURCE_DIR}/fixtures-local/aex" CACHE PATH
    "Local, gitignored directory holding the owner's .aex fixtures (ORDER 66 section 5)")

  add_library(qcore-plugin-aex-local-tests-compile OBJECT
    tests/local/test_aex_fixtures.cpp)
  target_link_libraries(qcore-plugin-aex-local-tests-compile PRIVATE
    qcore-plugin
    GTest::gtest
  )
  target_compile_definitions(qcore-plugin-aex-local-tests-compile PRIVATE
    QASSIMZ_AEX_FIXTURES_DIR="${QASSIMZ_AEX_FIXTURES_DIR}")
  qassimz_configure_test_target(qcore-plugin-aex-local-tests-compile)

  if(QASSIMZ_AEX_LOCAL_FIXTURES)
    add_executable(qcore-plugin-aex-local-tests
      $<TARGET_OBJECTS:qcore-plugin-aex-local-tests-compile>)
    target_link_libraries(qcore-plugin-aex-local-tests PRIVATE
      qcore-plugin
      GTest::gtest
      GTest::gtest_main
    )
    qassimz_configure_test_target(qcore-plugin-aex-local-tests)
    file(GLOB _qassimz_aex_fixtures CONFIGURE_DEPENDS
      "${QASSIMZ_AEX_FIXTURES_DIR}/*.aex")
    if(_qassimz_aex_fixtures)
      gtest_discover_tests(qcore-plugin-aex-local-tests
        DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}
        PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
    else()
      message(STATUS
        "qcore-plugin-aex-local-tests: no .aex fixture in ${QASSIMZ_AEX_FIXTURES_DIR}; "
        "the tests are built but not registered (ORDER 66 section 9 G3)")
    endif()
  endif()
endif()
