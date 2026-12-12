# apps/spike-dcomp-webview — SPIKE: can a Direct3D frame live inside the
# WebView2 window without tearing?
#
# Visual hosting (ICoreWebView2CompositionController + a DirectComposition
# visual tree), not a child HWND over the page. A D3D11 swapchain for
# composition renders an animated gradient quad as its own visual inside
# the rectangle the page reserves by CSS. The binary measures frame rate,
# vsync behaviour and CPU cost per frame, prints them, and exits. It is a
# spike target only: it changes no host behaviour and touches no deadline,
# teardown path or test bound.
find_package(unofficial-webview2 CONFIG REQUIRED)

add_executable(spike-dcomp-webview main.cpp)

target_link_libraries(spike-dcomp-webview PRIVATE
  unofficial::webview2::webview2
  d3d11
  dcomp
  dxgi
  d3dcompiler
  user32
  ole32
)

qassimz_configure_target(spike-dcomp-webview)

add_custom_command(TARGET spike-dcomp-webview POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    $<TARGET_FILE:unofficial::webview2::webview2>
    $<TARGET_FILE_DIR:spike-dcomp-webview>
  COMMENT "Copying WebView2Loader.dll next to spike-dcomp-webview.exe"
)

add_test(NAME spike-dcomp-webview COMMAND spike-dcomp-webview)
# 120 s covers the spike's own bounds with room to spare: a 30 s navigation
# budget, then the 4 s frame-measurement window, then teardown. The spike's
# budget, not this timeout, is what reports a slow navigation, so a red run
# says which of the two questions failed.
set_tests_properties(spike-dcomp-webview PROPERTIES
  TIMEOUT 120
  RUN_SERIAL TRUE
)
