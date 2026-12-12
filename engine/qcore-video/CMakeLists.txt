# engine/qcore-video — the video engine's first stage: the owning frame over
# qcore-media's frame descriptor, the frame request/response pair the host and
# the worker speak, a bounded frame cache with one eviction rule, and the
# decode scheduler skeleton that orders a sequence and hands frames back in
# presentation order (video Stage A, layer L3).
#
# Portable: no container parsing, no decoder binding, no GPU surface, no audio
# sync, no file I/O, no Win32 path. Dependencies are qcore-base and
# qcore-media, both at this layer or below (docs/QCORE_LAYERS.md).
add_library(qcore-video STATIC
  src/backend.cpp
  src/driver.cpp
  src/frame.cpp
  src/frame_cache.cpp
  src/pool.cpp
  src/request.cpp
  src/scheduler.cpp
)

target_include_directories(qcore-video PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-video)

find_package(Threads REQUIRED)

# The pool's state is guarded by one lock (E0.6): the release path runs on
# whichever thread drops the last holder, so the pool synchronises itself and
# needs the platform thread library.
target_link_libraries(qcore-video PUBLIC qcore-base qcore-media PRIVATE Threads::Threads)

# --- Tests -------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-video-tests
    tests/test_video_backend.cpp
    tests/test_video_cache.cpp
    tests/test_video_frame.cpp
    tests/test_video_pool.cpp
    tests/test_video_pool_threads.cpp
    tests/test_video_scheduler.cpp
  )
  target_link_libraries(qcore-video-tests PRIVATE
    qcore-video
    Threads::Threads
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qcore-video-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-video-tests
    DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT}
    PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})

  if(MSVC)
    add_test(NAME qcore-video-tests-pdb-file-exists
      COMMAND ${CMAKE_COMMAND}
        "-DFILES=$<TARGET_PDB_FILE:qcore-video-tests>"
        -P ${CMAKE_SOURCE_DIR}/cmake/check_pdb.cmake)
    set_tests_properties(qcore-video-tests-pdb-file-exists
      PROPERTIES TIMEOUT ${QASSIMZ_TEST_TIMEOUT})
  endif()
endif()
