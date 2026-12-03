# apps/qassimz-host — the first native Windows application (Phase 3).
# Step 1 wiring: the executable target, GUI subsystem, manifest, and the
# WebView2Loader.dll deployment copy. The real main() lands in Step 4.
add_executable(qassimz-host WIN32
  src/main.cpp
  qassimz-host.manifest
  qassimz-host.rc
)

target_link_libraries(qassimz-host PRIVATE
  qcore-host
  qcore-security
  qcore-storage
)

qassimz_configure_target(qassimz-host)
# WebView2Loader.dll is copied beside qassimz-host.exe below and imported
# directly by qcore-host (webview.cpp), so the loader must permit APPLICATION_DIR
# in addition to SYSTEM32 (Instinct amendment 2; installer must keep the app
# directory non-user-writable).
qassimz_harden_executable(qassimz-host SYSTEM32_AND_APP_DIR)

# The manifest is listed as a source: CMake passes it to the MSVC linker via
# /MANIFESTINPUT, so it is the ONLY manifest embedded in the .exe.
# NOTE (run #22): embedding it ALSO through qassimz-host.rc produced a
# duplicate MANIFEST resource (CVT1100 / LNK1123) — the linker already embeds
# its own manifest (/MANIFEST:EMBED) by default, so the .rc must NOT carry
# one. The .rc is listed above for the Step 4 version info only.
# NOTE (run #21): the WebView2 imported target is directory-scoped — the
# port's config file creates it with plain add_library(... IMPORTED), so the
# find_package() call in engine/qcore-host does NOT make it visible here
# (sibling directory). Each consumer directory calls find_package() itself.
find_package(unofficial-webview2 CONFIG REQUIRED)
add_custom_command(TARGET qassimz-host POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    $<TARGET_FILE:unofficial::webview2::webview2>
    $<TARGET_FILE_DIR:qassimz-host>
  COMMENT "Copying WebView2Loader.dll next to qassimz-host.exe"
)

# Step 4: the proof UI (ui/index.html + ui/fallback.html + their scripts
# and styles) lives next to the executable — the host resolves it from
# the exe path (resolve_ui_folder), never from the working directory.
# Copy the whole directory at build time, like the WebView2Loader.dll
# above, so the built exe runs standalone from its output folder.
add_custom_command(TARGET qassimz-host POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_directory
    ${CMAKE_CURRENT_SOURCE_DIR}/ui
    $<TARGET_FILE_DIR:qassimz-host>/ui
  COMMENT "Copying proof UI next to qassimz-host.exe"
)

# APP-04/APP-05 (defect sweep Commit 10): host path resolution +
# single-instance lock tests. The logic under test is portable
# (host_paths.hpp + qcore-storage's lock), so the suite runs on
# Linux as well as Windows.
if(QASSIMZ_BUILD_TESTS)
  find_package(GTest CONFIG REQUIRED)
  add_executable(qassimz-host-tests
    tests/test_host_paths.cpp
  )
  target_include_directories(qassimz-host-tests PRIVATE src)
  target_link_libraries(qassimz-host-tests PRIVATE
    qcore-storage
    GTest::gtest
    GTest::gtest_main
  )
  qassimz_configure_test_target(qassimz-host-tests)
  include(GoogleTest)
  gtest_discover_tests(qassimz-host-tests
    DISCOVERY_TIMEOUT ${QASSIMZ_GTEST_DISCOVERY_TIMEOUT})
endif()
