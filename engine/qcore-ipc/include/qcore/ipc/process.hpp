// qcore::ipc process management (Phase 4, Step 2): Windows Job
// Objects + child process launch.
//
// Public header is PURE C++20: no <windows.h> anywhere here. The
// implementation lives in src/process_win32.cpp (Windows only) and
// both classes are pimpls: on non-Windows platforms the implementation
// TU is not built and nothing may construct or use them.
//
// Job Objects: a job_object created by create() carries
// JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_
// UNHANDLED_EXCEPTION (IPC-06; breakaway is never permitted), so
// every process assigned to it
// dies automatically when the last job handle closes — including when
// the host process itself dies (no orphaned workers). The graceful
// path is separate: the host asks the worker to shut down (the demo
// worker answers "demo.shutdown", or the host closes the pipe) and
// waits; only if the worker is still alive after the grace period
// does the host terminate it (child_process::terminate) or close the
// job handle (the forced kill).
#pragma once

#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/ipc/first_frame.hpp"
#include "qcore/result.hpp"

namespace qcore::ipc {

// Options for job_object::create(). Defaulted so existing callers
// keep the exact pre-option behavior.
struct job_object_options {
  // JOB_OBJECT_LIMIT_ACTIVE_PROCESS cap: the maximum number of
  // processes that may be active in the job at once. Unset (the
  // default) = no active-process limit, as before. A limit of 1
  // means the single assigned process cannot spawn children of
  // its own (CreateProcess fails once the job is full).
  std::optional<std::uint32_t> active_process_limit;
};

// RAII Windows Job Object with KILL_ON_JOB_CLOSE. Assignment is by
// PID: assign() opens the process (PROCESS_SET_QUOTA |
// PROCESS_TERMINATE) and assigns it. Fails closed (err
// kIpcTransportError) when the environment forbids nested jobs — the
// caller decides whether to skip or fail (see the transport tests).
class job_object {
 public:
  // Creates the job and sets JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
  // (plus JOB_OBJECT_LIMIT_ACTIVE_PROCESS when
  // options.active_process_limit is set).
  static qcore::result<std::unique_ptr<job_object>> create(
      job_object_options options = {});

  ~job_object();

  job_object(const job_object&) = delete;
  job_object& operator=(const job_object&) = delete;
  job_object(job_object&&) = delete;
  job_object& operator=(job_object&&) = delete;

  qcore::result<void> assign(std::uint32_t pid);

  // IPC-07: assigns an already-open process handle (opaque void*
  // matching Win32 HANDLE) directly, without reopening by PID.
  // child_process::launch uses this with PROCESS_INFORMATION's
  // hProcess, so assignment never depends on a PID lookup racing
  // process exit/reuse. The caller keeps ownership of the handle.
  qcore::result<void> assign_process_handle(void* native_process_handle);

  // IPC-06: the job's current BasicLimitInformation.LimitFlags,
  // read back via QueryInformationJobObject (JobObjectExtendedLimit
  // Information). Lets callers/tests verify the hardened flag set:
  // KILL_ON_JOB_CLOSE | DIE_ON_UNHANDLED_EXCEPTION, breakaway never
  // permitted.
  qcore::result<std::uint32_t> limit_flags() const;

  // The job's current active-process count, read back via
  // QueryInformationJobObject (JobObjectBasicAccounting
  // Information). Lets callers/tests verify an
  // active_process_limit is actually enforced (a worker alone
  // in its job reports 1), instead of inferring enforcement
  // from a failed spawn.
  qcore::result<std::uint32_t> active_process_count() const;

  // Native job handle (opaque void* matching Win32 HANDLE),
  // non-owning: valid while this job_object lives. Lets
  // callers run their own QueryInformationJobObject checks.
  void* native_handle() const noexcept;

  // Closes the job handle. When the last handle closes, Windows kills
  // every assigned process (KILL_ON_JOB_CLOSE). Idempotent.
  void close() noexcept;

  bool is_valid() const noexcept;

 private:
  job_object() = default;

  struct impl;
  std::unique_ptr<impl> impl_;
};

struct child_process_options {
  // Executable path (UTF-8; converted to Wide internally, so Arabic
  // paths work). The command line is: "exe_path" + arguments.
  std::string exe_path;
  // Command-line tail after the exe path (UTF-8), e.g. the pipe name.
  // Never carries secrets: the session token goes in env_extra.
  // Raw tail, appended verbatim (legacy). Prefer arguments_list,
  // whose entries are quoted per CommandLineToArgvW rules (IPC-15).
  std::string arguments;
  // IPC-15: individual arguments, each quoted with
  // quote_windows_argument rules (spaces/quotes/backslashes safe).
  // When non-empty, used instead of the raw `arguments` tail.
  std::vector<std::string> arguments_list;
  // Extra environment variables (NAME, VALUE), merged over the parent
  // environment (an entry replaces a same-named parent variable).
  // The session token travels here (QASSIMZ_IPC_TOKEN=<64 hex chars>):
  // a per-process environment variable is not visible in Task Manager,
  // unlike the command line.
  std::vector<std::pair<std::string, std::string>> env_extra;
  // v1 containment (REG-264): the SID text of the AppContainer the child
  // must run inside, e.g. "S-1-15-2-...". Empty (the default) launches the
  // child exactly as before. When set, the launch carries
  // PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES with no capabilities, so the
  // child gets that container's token and no capability it was not granted.
  // A SID that does not parse fails the launch - there is no fallback to an
  // unrestricted child, because a silent fallback would ship the unsandboxed
  // path exactly when the sandbox broke.
  std::string app_container_sid;
  // Where the child's stderr goes (UTF-8 path). Empty (the default) discards
  // it, as before. A worker that fails closed and says why on stderr is the
  // difference between a diagnosis and a blind round.
  std::string stderr_path;
};

struct first_frame_handles {
  void* read_only_input = nullptr;   // borrowed Win32 file handle
  void* writable_output = nullptr;   // borrowed Win32 mapping handle
};

class child_process {
 public:
  // Launches the process. When `job` is non-null the child is created
  // suspended, assigned to the job, then resumed — so it can never run
  // outside the job. A failed assignment terminates the child and
  // returns err() (kIpcTransportError). The child gets no console
  // window (CREATE_NO_WINDOW) and inherits no handles.
  static qcore::result<std::unique_ptr<child_process>> launch(
      const child_process_options& options, job_object* job = nullptr);

  ~child_process();

  child_process(const child_process&) = delete;
  child_process& operator=(const child_process&) = delete;
  child_process(child_process&&) = delete;
  child_process& operator=(child_process&&) = delete;

  std::uint32_t pid() const noexcept;

  // Runs on the supervisor pump against this process object, never a PID
  // lookup. Ownership of the granted handles transfers when the request is
  // sent. On an unsent request only, reclaim them before the child sees them.
  qcore::result<first_frame_grant> grant_first_frame(first_frame_handles handles);
  void reclaim_unsent_first_frame(first_frame_grant grant) noexcept;

  // Waits up to `timeout` for the process to exit. Returns ok() with
  // the exit code on exit, err() (kIpcTimeout) on timeout, err()
  // (kIpcTransportError) on a Win32 failure.
  qcore::result<std::uint32_t> wait_for_exit(
      std::chrono::milliseconds timeout);

  // True while the process handle is still signalled as running.
  bool is_running() const noexcept;

  // TerminateProcess, best-effort (no error reporting: the caller is
  // already on the forced-kill path).
  void terminate() noexcept;

  // IPC-15: closes the child explicitly — terminates it first if it
  // is still running (no detached orphans when no job object owns
  // the lifetime), then closes the handle. Idempotent. Callers that
  // want a graceful exit wait_for_exit() before close().
  void close() noexcept;

 private:
  child_process() = default;

  struct impl;
  std::unique_ptr<impl> impl_;
};

}  // namespace qcore::ipc
