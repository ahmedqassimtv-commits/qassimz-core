// apps/qassimz-host — single-instance handoff branch (ORDER 54, Stage 1B).
//
// Isolated from wWinMain so the already-running decision is unit-testable
// without launching a GUI message box:
//   - If a document path was supplied on the command line, build a v1
//     activation_request (origin "shell") and deliver it to the running
//     instance through qcore::host::deliver_activation().
//       * On success: exit 0 silently (no window, no message box).
//       * On failure: show "QASSIMZ Host is already running." plus the
//         failure reason and exit with startup_failure_exit_code.
//   - If no document path was supplied, keep the existing behaviour:
//     show "QASSIMZ Host is already running." and exit with
//     startup_failure_exit_code.
#pragma once

#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

#include "command_line.hpp"
#include "qcore/host/activation.hpp"
#include "qcore/result.hpp"

namespace qassimz::host_app {

struct already_running_outcome {
  int exit_code = 0;
  bool show_message = false;
  std::string message;
};

using deliver_activation_fn = std::function<qcore::result<void>(
    const std::filesystem::path&, const qcore::host::activation_request&,
    std::chrono::milliseconds)>;

[[nodiscard]] already_running_outcome handle_already_running(
    const std::filesystem::path& activation_root,
    const std::optional<std::string>& document_path,
    int startup_failure_exit_code,
    std::chrono::milliseconds wait = qcore::host::kActivationDefaultWait,
    const deliver_activation_fn& deliver = {});

[[nodiscard]] already_running_outcome handle_already_running_launch(
    const std::filesystem::path& activation_root,
    const std::optional<launch_request>& launch,
    int startup_failure_exit_code,
    std::chrono::milliseconds wait = qcore::host::kActivationDefaultWait,
    const deliver_activation_fn& deliver = {});

}  // namespace qassimz::host_app
