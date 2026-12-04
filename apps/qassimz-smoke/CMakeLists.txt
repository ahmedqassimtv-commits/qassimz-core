# apps/qassimz-smoke — GAP-02 manual smoke binary (Issue #26, phase 1).
# Windows only. NOT a shipped product: the owner runs it on a real
# machine (standard user, Defender real-time ON, no exclusions) to
# prove the atomic_file Defender-lock retry and non-admin DPAPI
# behavior that hosted CI cannot. Console subsystem (wmain).
add_executable(qassimz-smoke
  src/main.cpp
)

target_link_libraries(qassimz-smoke PRIVATE
  qcore-security
  qcore-storage
)

qassimz_configure_target(qassimz-smoke)
