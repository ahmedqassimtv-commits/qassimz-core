# engine/qcore-base — the first real engine library (Phase 1 minimal slice:
# version + build info only; the full error/result model lands in Phase 3).
add_library(qcore-base STATIC
  src/version.cpp
  src/build_info.cpp
)

target_include_directories(qcore-base PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

qassimz_configure_target(qcore-base)

# Build type reported by qcore::build_type() (fallback "Unknown" for
# multi-config generators where CMAKE_BUILD_TYPE is empty at configure time).
if(CMAKE_BUILD_TYPE)
  set(QCORE_BUILD_TYPE_VALUE "${CMAKE_BUILD_TYPE}")
else()
  set(QCORE_BUILD_TYPE_VALUE "Unknown")
endif()

# Git commit embedded in qcore::git_commit(). Best effort: when the tree is
# not a git checkout (or git is missing) the value is "unknown" — never fake.
find_package(Git QUIET)
set(QCORE_GIT_COMMIT_VALUE "unknown")
if(GIT_FOUND)
  execute_process(
    COMMAND ${GIT_EXECUTABLE} rev-parse --short HEAD
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    OUTPUT_VARIABLE QCORE_GIT_COMMIT_VALUE
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET
  )
  if(NOT QCORE_GIT_COMMIT_VALUE)
    set(QCORE_GIT_COMMIT_VALUE "unknown")
  endif()
endif()

target_compile_definitions(qcore-base PRIVATE
  QCORE_BUILD_TYPE="${QCORE_BUILD_TYPE_VALUE}"
  QCORE_GIT_COMMIT="${QCORE_GIT_COMMIT_VALUE}"
)

# --- Tests ------------------------------------------------------------------
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)

  add_executable(qcore-base-tests tests/test_qcore_base.cpp)
  target_link_libraries(qcore-base-tests PRIVATE
    qcore-base
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_target(qcore-base-tests)

  include(GoogleTest)
  gtest_discover_tests(qcore-base-tests)
endif()
