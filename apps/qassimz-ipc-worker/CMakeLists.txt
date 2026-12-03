# apps/qassimz-ipc-worker — the standalone IPC demo worker
# (Phase 4, Step 2). Windows only: it speaks Named Pipes to a host.
# Console subsystem (wmain, no WinMain — MSVC picks wmainCRTStartup
# automatically for a console app that defines wmain).
add_executable(qassimz-ipc-worker
  src/main.cpp
)

target_link_libraries(qassimz-ipc-worker PRIVATE
  qcore-ipc
  qcore-security
)

# The worker uses the ipc detail helpers (hex token decode, env
# reading) — the ipc src dir is a PRIVATE include dir for this app
# only, never a public header path.
target_include_directories(qassimz-ipc-worker PRIVATE
  ${CMAKE_SOURCE_DIR}/engine/qcore-ipc/src
)

# The transport tests spawn this exe: it must sit next to the test
# binary (same shared output dir — see engine/qcore-ipc/CMakeLists)
# and be built before the tests run.
set_target_properties(qassimz-ipc-worker PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
if(TARGET qcore-ipc-tests)
  add_dependencies(qcore-ipc-tests qassimz-ipc-worker)
endif()

qassimz_configure_target(qassimz-ipc-worker)
# No side-by-side DLLs ship beside qassimz-ipc-worker.exe (Instinct amendment 2).
qassimz_harden_executable(qassimz-ipc-worker SYSTEM32_ONLY)
