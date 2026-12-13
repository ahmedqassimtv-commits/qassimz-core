# apps/qassimz-host — the first native Windows application (Phase 3).
# Step 1 wiring: the executable target, GUI subsystem, manifest, and the
# WebView2Loader.dll deployment copy. The real main() lands in Step 4.
add_executable(qassimz-host WIN32
  src/main.cpp
  src/app_state.cpp
  src/association_win32.cpp
  src/command_line.cpp
  src/crash_notice.cpp
  src/document_open.cpp
  src/document_router.cpp
  src/protocol_url.cpp
  src/recent_projects.cpp
  src/recent_projects_bridge.cpp
  src/selftest.cpp
  src/single_instance_handoff.cpp
  qassimz-host.manifest
  qassimz-host.rc
)

target_link_libraries(qassimz-host PRIVATE
  qcore-host
  qcore-security
  qcore-storage
  # D-15: SHGetKnownFolderPath for the one data root (host_paths).
  # ORDER 54 PR 4: advapi32 for per-user HKCU registry association.
  advapi32
  ole32
  shell32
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
# D-16: a POST_BUILD copy_directory never re-runs when a UI file is
# edited and never prunes deleted files, so the shipped UI could
# silently differ from the source. The custom command below depends
# on every UI source file (CONFIGURE_DEPENDS re-globs on change),
# syncs through cmake/sync_ui.cmake (copy changed, delete stale),
# and stamps its output so an unchanged tree is a no-op.
file(GLOB_RECURSE QASSIMZ_UI_FILES CONFIGURE_DEPENDS
  ${CMAKE_CURRENT_SOURCE_DIR}/ui/*)
add_custom_command(
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/ui-sync.stamp
  COMMAND ${CMAKE_COMMAND}
    -DSRC=${CMAKE_CURRENT_SOURCE_DIR}/ui
    -DDST=$<TARGET_FILE_DIR:qassimz-host>/ui
    -P ${CMAKE_SOURCE_DIR}/cmake/sync_ui.cmake
  COMMAND ${CMAKE_COMMAND} -E touch
    ${CMAKE_CURRENT_BINARY_DIR}/ui-sync.stamp
  DEPENDS ${QASSIMZ_UI_FILES}
    ${CMAKE_SOURCE_DIR}/cmake/sync_ui.cmake
  COMMENT "Syncing proof UI next to qassimz-host.exe"
  VERBATIM)
add_custom_target(qassimz-host-ui ALL
  DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/ui-sync.stamp)
add_dependencies(qassimz-host-ui qassimz-host)

if(QASSIMZ_BUILD_TESTS)
  add_subdirectory(tests)
endif()
