# apps/qassimz-host — the first native Windows application (Phase 3).
# Step 1 wiring: the executable target, GUI subsystem, manifest, and the
# WebView2Loader.dll deployment copy. The real main() lands in Step 4.
add_executable(qassimz-host WIN32
  src/main.cpp
  qassimz-host.rc
)

target_link_libraries(qassimz-host PRIVATE
  qcore-host
)

qassimz_configure_target(qassimz-host)

# Deployment: WebView2Loader.dll must sit next to the .exe (dynamic linkage,
# project default triplet). The ui/ folder copy lands in Step 4 with the UI.
add_custom_command(TARGET qassimz-host POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    $<TARGET_FILE:unofficial::webview2::webview2>
    $<TARGET_FILE_DIR:qassimz-host>
  COMMENT "Copying WebView2Loader.dll next to qassimz-host.exe"
)
