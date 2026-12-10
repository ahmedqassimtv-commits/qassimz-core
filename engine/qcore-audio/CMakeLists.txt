# engine/qcore-audio — the audio engine: sample formats, channel layouts, the
# buffer and block descriptors, the f32 mix bus and the metering path
# (audio Stage A, layer L3).
#
# Portable: no codec, no file I/O, no device, no Win32 path, no GPU. The only
# dependency is qcore-base, the layer below it; nothing in this module may
# include a module above L1 (docs/QCORE_LAYERS.md).
add_library(qcore-audio STATIC
  src/buffer.cpp
  src/meter.cpp
  src/mixer.cpp
  src/sample.cpp
)

target_include_directories(qcore-audio PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-audio)

target_link_libraries(qcore-audio PUBLIC qcore-base)

# --- Tests -------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-audio-tests
    tests/test_audio_buffer.cpp
    tests/test_audio_meter.cpp
    tests/test_audio_mixer.cpp
    tests/test_audio_sample.cpp
  )
  target_link_libraries(qcore-audio-tests PRIVATE
    qcore-audio
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-audio-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-audio-tests
    DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}
    PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

  if(MSVC)
    add_test(NAME qcore-audio-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-audio-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-audio-tests-pdb-file-exists
      PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
