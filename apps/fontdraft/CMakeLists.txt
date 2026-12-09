# apps/fontdraft — FontDraft, the fonts app (ORDER 66 Stage B).
# Windows only (Win32 + WebView2), like apps/qassimz-host. The bridge
# payload logic it shares with the tests is portable and lives in
# src/fonts_bridge.cpp; the tests directory is added on Linux too
# (root CMakeLists), so the payloads are covered there as well.
add_executable(fontdraft WIN32
  src/main.cpp
  src/fonts_bridge.cpp
  src/fonts_activation.cpp
  # Listed as a source so CMake hands it to the MSVC linker via
  # /MANIFESTINPUT: the only manifest embedded in the .exe (same rule as
  # apps/qassimz-host). Without it the process is not DPI aware, Windows
  # virtualises its window coordinates, and the WebView2 controller ends up
  # bounded to a fraction of the client area at 125%/150% scaling.
  fontdraft.manifest
  # Portable: classifies the folder the archive was unpacked into, copies the
  # panel into the app's data folder with SHA-256 verification, and proves the
  # copy is readable before the virtual host is mapped to it. Portable so its
  # tests run on the Linux leg too.
  src/ui_staging.cpp
)

target_include_directories(fontdraft PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(fontdraft PRIVATE
  qcore-host
  qcore-fonts
  qcore-json
  qcore-base
  qcore-logging
  # The index is fetched by this process over https (ORDER 66 section 6.2:
  # the engine has no HTTP client and an https URL is not fetchable from
  # inside it). WinHTTP is a Win32 import, not an engine dependency.
  winhttp
  shell32
  # CoTaskMemFree after SHGetKnownFolderPath.
  ole32
)

qassimz_configure_target(fontdraft)
qassimz_harden_executable(fontdraft SYSTEM32_AND_APP_DIR)

# WebView2Loader.dll sits beside the exe, and the imported target is
# directory-scoped, so this directory calls find_package itself (same
# reason as apps/qassimz-host).
find_package(unofficial-webview2 CONFIG REQUIRED)
add_custom_command(TARGET fontdraft POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    $<TARGET_FILE:unofficial::webview2::webview2>
    $<TARGET_FILE_DIR:fontdraft>
  COMMENT "Copying WebView2Loader.dll next to fontdraft.exe"
)

# The panel IS packages/qassimz-font-panel: the host resolves ui/ next to
# the exe, so the package is synced there at build time (copy changed,
# delete stale) instead of being duplicated in this directory.
file(GLOB_RECURSE FONTDRAFT_PANEL_FILES CONFIGURE_DEPENDS
  ${CMAKE_SOURCE_DIR}/packages/qassimz-font-panel/*)
add_custom_command(
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/ui-sync.stamp
  COMMAND ${CMAKE_COMMAND}
    -DSRC=${CMAKE_SOURCE_DIR}/packages/qassimz-font-panel
    -DDST=$<TARGET_FILE_DIR:fontdraft>/ui
    -P ${CMAKE_SOURCE_DIR}/cmake/sync_ui.cmake
  COMMAND ${CMAKE_COMMAND} -E touch
    ${CMAKE_CURRENT_BINARY_DIR}/ui-sync.stamp
  DEPENDS ${FONTDRAFT_PANEL_FILES}
    ${CMAKE_SOURCE_DIR}/cmake/sync_ui.cmake
  COMMENT "Syncing the font panel next to fontdraft.exe"
  VERBATIM)
add_custom_target(fontdraft-panel ALL
  DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/ui-sync.stamp)
add_dependencies(fontdraft-panel fontdraft)

if(QASSIMZ_BUILD_TESTS)
  add_subdirectory(tests)
endif()
