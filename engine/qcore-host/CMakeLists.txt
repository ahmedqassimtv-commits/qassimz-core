# engine/qcore-host — the native Windows application host (Phase 3).
# Step 1 wiring: the library target + its links. The real contracts and
# implementation land in Step 2 (pure-logic core) and Step 3 (WebView2
# adapter); the stub source below is replaced then.
add_library(qcore-host STATIC
  src/host.cpp
)

target_include_directories(qcore-host PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

# Phase 02 libraries (PUBLIC: the host's public contracts use qcore types).
target_link_libraries(qcore-host PUBLIC
  qcore-base
  qcore-logging
  qcore-diagnostics
)

# WebView2 SDK (vcpkg port `webview2` 1.0.4370.26 at the pinned baseline;
# pulls WIL automatically). PRIVATE: the adapter's implementation needs it,
# but the public headers never include WebView2/COM (isolation rule, §2.1).
find_package(unofficial-webview2 CONFIG REQUIRED)
target_link_libraries(qcore-host PRIVATE
  unofficial::webview2::webview2
)

if(WIN32)
  # dwmapi: DWMWA_USE_IMMERSIVE_DARK_MODE (dark title bar, best-effort) —
  # used by window.cpp from Step 3 onward.
  target_link_libraries(qcore-host PRIVATE dwmapi)
endif()

qassimz_configure_target(qcore-host)
