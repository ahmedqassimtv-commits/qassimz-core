// Two-process handoff probe for ORDER 54 Stage 1 PR 2, following the
// qcore-host-activation-holder pattern.
//
// Runs as a GUI (WIN32) process with no window. Reads the test activation
// root from QCORE_HANDOFF_PROBE_ROOT, parses its real Win32 command line
// with parse_command_line_win32(), attempts to acquire the real
// instance_lock under that root, and when the lock fails with
// kStorageAlreadyRunning runs handle_already_running() to deliver the
// activation record to the running host and exit 0 silently.
#include <windows.h>

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include "command_line.hpp"
#include "host_paths.hpp"
#include "qcore/host/host.hpp"
#include "qcore/storage/errors.hpp"
#include "qcore/storage/instance_lock.hpp"
#include "single_instance_handoff.hpp"

namespace {

std::optional<std::filesystem::path> read_probe_root() {
  const DWORD needed =
      ::GetEnvironmentVariableW(L"QCORE_HANDOFF_PROBE_ROOT", nullptr, 0);
  if (needed == 0) {
    return std::nullopt;
  }
  std::wstring buf(static_cast<std::size_t>(needed), L'\0');
  const DWORD written =
      ::GetEnvironmentVariableW(L"QCORE_HANDOFF_PROBE_ROOT", buf.data(), needed);
  if (written == 0 || written >= needed) {
    return std::nullopt;
  }
  buf.resize(static_cast<std::size_t>(written));
  return std::filesystem::path(buf);
}

}  // namespace

int WINAPI wWinMain(_In_ HINSTANCE /*instance*/,
                    _In_opt_ HINSTANCE /*prev_instance*/,
                    _In_ PWSTR command_line, _In_ int /*show_command*/) {
  const auto root = read_probe_root();
  if (!root.has_value()) {
    return 64;
  }
  const auto parsed = qassimz::host_app::parse_launch_win32(command_line);
  const std::optional<qassimz::host_app::launch_request> launch =
      parsed.has_value() ? parsed.value() : std::nullopt;

  const auto lock_result = qcore::storage::instance_lock::acquire(
      qassimz::host_app::instance_lock_file(*root));
  if (lock_result.has_value()) {
    // Expected the running host to hold the lock in the two-process test.
    return 65;
  }
  if (lock_result.error().code !=
      qcore::storage::errors::kStorageAlreadyRunning) {
    return 66;
  }

  const qassimz::host_app::already_running_outcome outcome =
      qassimz::host_app::handle_already_running_launch(
          *root, launch, qcore::host::kExitStartupFailure,
          std::chrono::milliseconds{8000});
  return outcome.exit_code;
}
