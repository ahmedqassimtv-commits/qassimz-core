# apps/spike-appcontainer — SPIKE: can the desktop host and a worker inside an
# AppContainer talk over qcore-ipc's named-pipe transport?
#
# One binary, two modes: the host (default) creates an AppContainer profile,
# grants the directories a container child needs, then launches itself into the
# container three times - once per pipe security shape - and finally launches
# the real qassimz-ipc-worker.exe into the same container. Each run prints
# `SPIKE-RESULT` lines and exits 0: a spike reports, it does not assert. It is a
# spike target only and changes no host behaviour.
add_executable(spike-appcontainer main.cpp)

target_link_libraries(spike-appcontainer PRIVATE
  userenv
  advapi32
)

qassimz_configure_target(spike-appcontainer)

# Not under AddressSanitizer: the test spawns a child process into an
# AppContainer, and the sanitizer runtime inside a container measures the
# sanitizer rather than the transport.
if(NOT QASSIMZ_ENABLE_ASAN)
  add_test(NAME spike-appcontainer COMMAND spike-appcontainer)
  # Three launches at a 25 s connect timeout each, then the worker run at 20 s,
  # so 180 s covers the spike's own bounds with room for a slow runner. The
  # spike's budgets, not this timeout, are what report a refused connection.
  set_tests_properties(spike-appcontainer PROPERTIES
    TIMEOUT 180
    RUN_SERIAL TRUE
  )
endif()
