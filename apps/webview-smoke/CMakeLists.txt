# apps/webview-smoke — a real WebView2 in CI.
#
# The blank-window defect only reproduced on the owner's machine: the virtual
# host mapping was accepted, the navigation policy allowed the URL, and the
# first navigation failed anyway with no error recorded. This binary creates a
# hidden WebView2, maps a temporary folder to a test host with the same access
# kind the host uses, navigates, and prints the outcome. Registered as a CTest
# test, so the Windows legs run it and a break shows up as a red job instead of
# a dark window on somebody's desktop.
find_package(unofficial-webview2 CONFIG REQUIRED)

add_executable(webview-smoke main.cpp)

target_link_libraries(webview-smoke PRIVATE
  unofficial::webview2::webview2
  user32
  ole32
)

qassimz_configure_target(webview-smoke)

# WebView2Loader.dll has to sit beside the exe (same rule as the apps).
add_custom_command(TARGET webview-smoke POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    $<TARGET_FILE:unofficial::webview2::webview2>
    $<TARGET_FILE_DIR:webview-smoke>
  COMMENT "Copying WebView2Loader.dll next to webview-smoke.exe"
)

add_test(NAME webview-smoke COMMAND webview-smoke)
set_tests_properties(webview-smoke PROPERTIES
  # Three navigations, each with a 30 s budget: about:blank, the mapped
  # folder root, and the mapped index.html.
  TIMEOUT 200
  # The runner has no interactive desktop. The test creates a hidden window and
  # never shows it, so it does not need one; the property records that nothing
  # here depends on a visible session.
  RUN_SERIAL TRUE
)
