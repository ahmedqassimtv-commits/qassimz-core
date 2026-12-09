# engine/qcore-plugin — the plugin boundary: one ABI, a registry, a loader, two
# built-in adapters and a sample plugin (ORDER 65 item 5 / Stage F, layer L4).
#
# Portable in the sense the rest of the engine means by it: the loader uses
# LoadLibraryExW on Windows and dlopen elsewhere, and the module's suites run on
# both, so the plugin path is exercised on Linux CI as well as the Windows jobs.
# Nothing here is Win32-only, so no source is behind a NOT-WIN32 genex.
add_library(qcore-plugin STATIC
  src/loader.cpp
  src/registry.cpp
  src/builtins.cpp
)

target_include_directories(qcore-plugin PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-plugin)

# The ABI header is public and must stay C-compatible, so it is a plain header
# directory, not a C++ interface. qcore-image and qcore-color are the L3 modules
# the two built-in adapters sit on; qcore-security supplies the SHA-256 the load
# log records.
target_link_libraries(qcore-plugin
  PUBLIC
    qcore-base
    qcore-media
  PRIVATE
    qcore-logging
    qcore-security
    qcore-image
    qcore-color
)

# --- Sample plugins -----------------------------------------------------------
# Built from the public header only, with no qcore library linked, which is what
# proves the header is sufficient. They are MODULE libraries: a plugin is loaded
# by the host, never linked into it.
function(qcore_plugin_sample target source)
  add_library(${target} MODULE ${source})
  target_include_directories(${target} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
  set_target_properties(${target} PROPERTIES
    PREFIX ""
    OUTPUT_NAME "${target}.qplug"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugins"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/plugins"
    CXX_VISIBILITY_PRESET hidden)
  qassimz_configure_target(${target})
endfunction()

qcore_plugin_sample(qcore-plugin-sample-exposure samples/exposure/exposure_effect.cpp)

# One deliberately broken plugin per refusal case, all from one source.
set(QCORE_BAD_VARIANTS
  no_metadata
  abi2
  small_struct
  empty_id
  no_class
  missing_entry
  error_render)
foreach(variant IN LISTS QCORE_BAD_VARIANTS)
  qcore_plugin_sample(qcore-plugin-bad-${variant} samples/bad/bad_plugin.cpp)
  string(TOUPPER "${variant}" variant_upper)
  target_compile_definitions(qcore-plugin-bad-${variant} PRIVATE
    "QCORE_BAD_${variant_upper}=1")
endforeach()

# --- Tests -------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-plugin-tests
    tests/test_plugin_loader.cpp
    tests/test_plugin_registry.cpp
    tests/test_plugin_builtins.cpp
  )
  target_link_libraries(qcore-plugin-tests PRIVATE
    qcore-plugin
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-plugin-tests)

  # The test opens the built sample plugins by absolute path, so it needs the
  # files to exist before it runs and no copy step at run time.
  add_dependencies(qcore-plugin-tests
    qcore-plugin-sample-exposure
    qcore-plugin-bad-no_metadata
    qcore-plugin-bad-abi2
    qcore-plugin-bad-small_struct
    qcore-plugin-bad-empty_id
    qcore-plugin-bad-no_class
    qcore-plugin-bad-missing_entry
    qcore-plugin-bad-error_render)
  target_compile_definitions(qcore-plugin-tests PRIVATE
    "QCORE_TEST_SAMPLE_PLUGIN=\"$<TARGET_FILE:qcore-plugin-sample-exposure>\""
    "QCORE_TEST_BAD_NO_METADATA=\"$<TARGET_FILE:qcore-plugin-bad-no_metadata>\""
    "QCORE_TEST_BAD_ABI2=\"$<TARGET_FILE:qcore-plugin-bad-abi2>\""
    "QCORE_TEST_BAD_SMALL_STRUCT=\"$<TARGET_FILE:qcore-plugin-bad-small_struct>\""
    "QCORE_TEST_BAD_EMPTY_ID=\"$<TARGET_FILE:qcore-plugin-bad-empty_id>\""
    "QCORE_TEST_BAD_NO_CLASS=\"$<TARGET_FILE:qcore-plugin-bad-no_class>\""
    "QCORE_TEST_BAD_MISSING_ENTRY=\"$<TARGET_FILE:qcore-plugin-bad-missing_entry>\""
    "QCORE_TEST_BAD_ERROR_RENDER=\"$<TARGET_FILE:qcore-plugin-bad-error_render>\"")

  include(GoogleTest)
  gtest_discover_tests(qcore-plugin-tests
    DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}
    PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

  if(MSVC)
    add_test(NAME qcore-plugin-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-plugin-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-plugin-tests-pdb-file-exists
      PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
