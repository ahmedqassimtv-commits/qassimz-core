// apps/qassimz-host — single-instance handoff implementation (ORDER 54,
// Stage 1B).
#include "single_instance_handoff.hpp"

#include <string>

namespace qassimz::host_app {
namespace {

constexpr const char* kAlreadyRunningMessage =
    "QASSIMZ Host is already running.";

}  // namespace

already_running_outcome handle_already_running_launch(
    const std::filesystem::path& activation_root,
    const std::optional<launch_request>& launch,
    const int startup_failure_exit_code, const std::chrono::milliseconds wait,
    const deliver_activation_fn& deliver) {
  if (!launch.has_value()) {
    return already_running_outcome{startup_failure_exit_code, true,
                                   kAlreadyRunningMessage};
  }

  qcore::host::activation_request request;
  request.schema_version = qcore::host::kActivationSchemaVersion;
  request.action = "open";
  request.path = launch->path;
  request.doc_type = launch->doc_type;
  request.origin = launch->origin.empty() ? "shell" : launch->origin;

  const qcore::result<void> delivered =
      deliver ? deliver(activation_root, request, wait)
              : qcore::host::deliver_activation(activation_root, request, wait);
  if (delivered.has_value()) {
    return already_running_outcome{0, false, {}};
  }

  const qcore::error& err = delivered.error();
  std::string message = kAlreadyRunningMessage;
  message += "\n\nCould not hand off the document: ";
  message += err.message;
  message += " (error ";
  message += std::to_string(err.code);
  message += ")";
  return already_running_outcome{startup_failure_exit_code, true,
                                 std::move(message)};
}

already_running_outcome handle_already_running(
    const std::filesystem::path& activation_root,
    const std::optional<std::string>& document_path,
    const int startup_failure_exit_code, const std::chrono::milliseconds wait,
    const deliver_activation_fn& deliver) {
  std::optional<launch_request> launch;
  if (document_path.has_value()) {
    launch = launch_request{*document_path, {}, "shell"};
  }
  return handle_already_running_launch(
      activation_root, launch, startup_failure_exit_code, wait, deliver);
}

}  // namespace qassimz::host_app
