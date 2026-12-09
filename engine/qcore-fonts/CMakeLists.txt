# engine/qcore-fonts — the font library: index, store, activation (ORDER 66).
# Public headers (include/qcore/fonts/) are pure C++20: no windows.h, no
# vendor headers. There is no HTTP client here on purpose; the host fetches
# and hands this module a path through file_source (ORDER 66 section 6.2).
add_library(qcore-fonts STATIC
  src/index_parser.cpp
  src/file_source.cpp
  src/store.cpp
)

target_include_directories(qcore-fonts PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-fonts)

target_link_libraries(qcore-fonts PUBLIC
  qcore-base
  qcore-json
  qcore-logging
  qcore-storage
  qcore-security
)

if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-fonts-tests
    tests/test_fonts_index.cpp
    tests/test_fonts_store.cpp
  )
  target_compile_definitions(qcore-fonts-tests PRIVATE
    QCORE_FONTS_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
  )
  target_link_libraries(qcore-fonts-tests PRIVATE
    qcore-fonts
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-fonts-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-fonts-tests DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT} PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
endif()
