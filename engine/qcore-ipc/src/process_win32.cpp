// qcore::ipc process management implementation (Phase 4, Step 2).
// Windows only: Job Objects (KILL_ON_JOB_CLOSE) + child process
// launch with a per-process environment block.
//
// The child is created suspended when a job is given, assigned to the
// job, then resumed — so it can never run outside the job. The session
// token travels in the environment block (QASSIMZ_IPC_TOKEN), never on
// the command line.
#include "qcore/ipc/process.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <windows.h>
#include <sddl.h>
#include <wchar.h>

#include "detail/win32_util.hpp"
#include "qcore/error.hpp"
#include "qcore/ipc/protocol.hpp"
#include "qcore/resource.hpp"
#include "qcore/security/secret_buffer.hpp"

namespace qcore::ipc {
namespace {

qcore::error ipc_error(int code, const std::string& message) {
  return qcore::make_error(code, message, "qcore.ipc");
}

// A grant carries handle values as integers so they can travel in the IPC
// payload; this is the one place they become HANDLEs again.
HANDLE handle_from_value(std::uint64_t value) noexcept {
  HANDLE handle = INVALID_HANDLE_VALUE;
  static_assert(sizeof(handle) == sizeof(value), "handle and grant widths differ");
  std::memcpy(static_cast<void*>(&handle), static_cast<const void*>(&value),
              sizeof handle);
  return handle;
}

qcore::error transport_error(const std::string& what, DWORD code) {
  return qcore::make_error(errors::kIpcTransportError,
                           what + " (win32=" + std::to_string(code) + ")",
                           "qcore.ipc");
}

// Parses a double-NUL-terminated environment block into entries.
std::vector<std::wstring> parse_env_block(LPWCH block) {
  std::vector<std::wstring> entries;
  for (LPWCH cursor = block; *cursor != L'\0';) {
    std::wstring entry(cursor);
    entries.push_back(entry);
    cursor += entry.size() + 1U;
  }
  return entries;
}

// Builds a double-NUL-terminated environment block: the parent
// environment plus `extra` (an entry replaces a same-named parent
// variable — names compare case-insensitively, as on Windows).
qcore::result<std::vector<wchar_t>> build_env_block(
    const std::vector<std::pair<std::string, std::string>>& extra) {
  LPWCH parent = ::GetEnvironmentStringsW();
  if (parent == nullptr) {
    return qcore::result<std::vector<wchar_t>>::err(
        transport_error("GetEnvironmentStrings failed", ::GetLastError()));
  }
  std::vector<std::wstring> entries = parse_env_block(parent);
  ::FreeEnvironmentStringsW(parent);
  const qcore::scope_exit wipe_entries([&entries]() noexcept {
    for (std::wstring& e : entries) {
      if (!e.empty()) {
        qcore::security::secure_zero(e.data(), e.size() * sizeof(wchar_t));
      }
    }
  });
  std::vector<std::wstring> seen_names;
  for (const auto& [name, value] : extra) {
    // IPC-15: validate the child's environment entries before they
    // reach the block — an empty name, a name containing '=' or a
    // NUL, or a NUL in the value would corrupt the block's
    // NAME=VALUE\0 structure; duplicate names (case-insensitive)
    // are rejected instead of silently shadowing.
    const auto env_invalid = [](const char* message) {
      return qcore::result<std::vector<wchar_t>>::err(
          ipc_error(qcore::errors::kInvalidArgument, message));
    };
    if (name.empty() || name.find('=') != std::string::npos ||
        name.find('\0') != std::string::npos) {
      return env_invalid("environment variable name is invalid");
    }
    if (value.find('\0') != std::string::npos) {
      return env_invalid("environment variable value contains a NUL");
    }
    auto name_wide = detail::utf8_to_wide(name);
    if (!name_wide.has_value()) {
      return qcore::result<std::vector<wchar_t>>::err(name_wide.error());
    }
    auto value_wide_res = detail::utf8_to_wide(value);
    if (!value_wide_res.has_value()) {
      return qcore::result<std::vector<wchar_t>>::err(value_wide_res.error());
    }
    std::wstring value_wide = std::move(value_wide_res).take_value();
    const qcore::scope_exit wipe_value([&value_wide]() noexcept {
      if (!value_wide.empty()) {
        qcore::security::secure_zero(value_wide.data(),
                                     value_wide.size() * sizeof(wchar_t));
      }
    });
    const std::wstring& name_value = name_wide.value();
    for (const std::wstring& seen : seen_names) {
      if (seen.size() == name_value.size() &&
          ::_wcsnicmp(seen.c_str(), name_value.c_str(), seen.size()) == 0) {
        return qcore::result<std::vector<wchar_t>>::err(ipc_error(
            qcore::errors::kInvalidArgument,
            "duplicate environment variable name"));
      }
    }
    seen_names.push_back(name_value);
    std::wstring entry;
    entry.reserve(name_value.size() + 1U + value_wide.size());
    entry.append(name_value);
    entry.push_back(L'=');
    entry.append(value_wide);
    const qcore::scope_exit wipe_entry([&entry]() noexcept {
      if (!entry.empty()) {
        qcore::security::secure_zero(entry.data(),
                                     entry.size() * sizeof(wchar_t));
      }
    });
    bool replaced = false;
    for (auto& existing : entries) {
      const std::size_t equals = existing.find(L'=');
      if (equals != std::wstring::npos && equals > 0U &&
          name_value.size() == equals &&
          ::_wcsnicmp(existing.c_str(), name_value.c_str(), equals) == 0) {
        if (!existing.empty()) {
          qcore::security::secure_zero(existing.data(),
                                       existing.size() * sizeof(wchar_t));
        }
        existing = entry;
        replaced = true;
        break;
      }
    }
    if (!replaced) {
      entries.push_back(entry);
    }
  }
  std::vector<wchar_t> block;
  for (const auto& entry : entries) {
    block.insert(block.end(), entry.begin(), entry.end());
    block.push_back(L'\0');
  }
  block.push_back(L'\0');
  return qcore::result<std::vector<wchar_t>>::ok(std::move(block));
}

}  // namespace

struct job_object::impl {
  HANDLE job = nullptr;
};

qcore::result<std::unique_ptr<job_object>> job_object::create(
    job_object_options options) {
  HANDLE raw = ::CreateJobObjectW(nullptr, nullptr);
  if (raw == nullptr) {
    return qcore::result<std::unique_ptr<job_object>>::err(
        transport_error("CreateJobObject failed", ::GetLastError()));
  }
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
  // IPC-06: lifetime isolation (KILL_ON_JOB_CLOSE) plus
  // DIE_ON_UNHANDLED_EXCEPTION so a crashed worker terminates
  // instead of hanging in Windows Error Reporting. Breakaway
  // (JOB_OBJECT_LIMIT_BREAKAWAY_OK / SILENT_BREAKAWAY_OK) is
  // deliberately never set: children cannot leave the job.
  info.BasicLimitInformation.LimitFlags =
      JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
      JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
  // Phase 06 Step 2 (worker child-spawn ban): when the caller sets
  // an active-process limit, cap the job at that many simultaneous
  // processes. The supervisor sets 1 for the worker, so the worker
  // itself fills the job and any CreateProcess it attempts fails.
  // Unset keeps the pre-option flag set exactly.
  if (options.active_process_limit.has_value()) {
    info.BasicLimitInformation.LimitFlags |=
        JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
    info.BasicLimitInformation.ActiveProcessLimit =
        *options.active_process_limit;
  }
  if (::SetInformationJobObject(raw, JobObjectExtendedLimitInformation,
                                &info, sizeof(info)) == FALSE) {
    const DWORD error = ::GetLastError();
    ::CloseHandle(raw);
    return qcore::result<std::unique_ptr<job_object>>::err(
        transport_error("SetInformationJobObject failed", error));
  }
  auto job = std::unique_ptr<job_object>(new job_object());
  job->impl_ = std::make_unique<impl>();
  job->impl_->job = raw;
  return qcore::result<std::unique_ptr<job_object>>::ok(std::move(job));
}

job_object::~job_object() { close(); }

qcore::result<void> job_object::assign_process_handle(
    void* native_process_handle) {
  if (impl_->job == nullptr) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument, "job object is closed"));
  }
  if (native_process_handle == nullptr ||
      native_process_handle == INVALID_HANDLE_VALUE) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument,
        "native_process_handle must be a valid process handle"));
  }
  const BOOL assigned =
      ::AssignProcessToJobObject(impl_->job, native_process_handle);
  if (assigned == FALSE) {
    return qcore::result<void>::err(
        transport_error("AssignProcessToJobObject failed", ::GetLastError()));
  }
  return qcore::result<void>::ok();
}

qcore::result<void> job_object::assign(std::uint32_t pid) {
  HANDLE process = ::OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE,
                                 FALSE, pid);
  if (process == nullptr) {
    return qcore::result<void>::err(
        transport_error("OpenProcess failed", ::GetLastError()));
  }
  auto assigned = assign_process_handle(process);
  ::CloseHandle(process);
  return assigned;
}

qcore::result<std::uint32_t> job_object::limit_flags() const {
  if (impl_->job == nullptr) {
    return qcore::result<std::uint32_t>::err(ipc_error(
        qcore::errors::kInvalidArgument, "job object is closed"));
  }
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
  DWORD returned = 0;
  if (::QueryInformationJobObject(impl_->job,
                                  JobObjectExtendedLimitInformation, &info,
                                  sizeof(info), &returned) == FALSE) {
    return qcore::result<std::uint32_t>::err(
        transport_error("QueryInformationJobObject failed", ::GetLastError()));
  }
  return qcore::result<std::uint32_t>::ok(
      static_cast<std::uint32_t>(info.BasicLimitInformation.LimitFlags));
}

qcore::result<std::uint32_t> job_object::active_process_count() const {
  if (impl_->job == nullptr) {
    return qcore::result<std::uint32_t>::err(ipc_error(
        qcore::errors::kInvalidArgument, "job object is closed"));
  }
  JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
  DWORD returned = 0;
  if (::QueryInformationJobObject(impl_->job,
                                  JobObjectBasicAccountingInformation,
                                  &info, sizeof(info),
                                  &returned) == FALSE) {
    return qcore::result<std::uint32_t>::err(transport_error(
        "QueryInformationJobObject failed", ::GetLastError()));
  }
  return qcore::result<std::uint32_t>::ok(
      static_cast<std::uint32_t>(info.ActiveProcesses));
}

void* job_object::native_handle() const noexcept {
  return impl_->job;
}

void job_object::close() noexcept {
  if (impl_->job != nullptr) {
    ::CloseHandle(impl_->job);
    impl_->job = nullptr;
  }
}

bool job_object::is_valid() const noexcept {
  return impl_->job != nullptr;
}

struct child_process::impl {
  HANDLE process = nullptr;
  std::uint32_t pid = 0;
};

qcore::result<std::unique_ptr<child_process>> child_process::launch(
    const child_process_options& options, job_object* job) {
  if (options.exe_path.empty()) {
    return qcore::result<std::unique_ptr<child_process>>::err(
        ipc_error(qcore::errors::kInvalidArgument,
                  "exe_path must not be empty"));
  }
  auto exe = detail::utf8_to_wide(options.exe_path);
  if (!exe.has_value()) {
    return qcore::result<std::unique_ptr<child_process>>::err(exe.error());
  }
  auto args = detail::utf8_to_wide(options.arguments);
  if (!args.has_value()) {
    return qcore::result<std::unique_ptr<child_process>>::err(args.error());
  }
  auto env = build_env_block(options.env_extra);
  if (!env.has_value()) {
    return qcore::result<std::unique_ptr<child_process>>::err(env.error());
  }
  // CreateProcessW may modify the command line AND the environment
  // block: both must be mutable buffers. command_line is already a
  // local mutable wstring. For the environment, result<T>::value()
  // has no non-const overload, so env.value().data() would be
  // const wchar_t* and cannot convert to CreateProcessW's LPVOID
  // lpEnvironment (C2664) — take the block out of the result into a
  // local that stays alive until the call returns. NEVER cast the
  // const away.
  std::vector<wchar_t> env_block = std::move(env).take_value();
  const qcore::scope_exit wipe_env_block([&env_block]() noexcept {
    if (!env_block.empty()) {
      qcore::security::secure_zero(env_block.data(),
                                   env_block.size() * sizeof(wchar_t));
    }
  });
  // IPC-15: the exe path and each arguments_list entry are quoted
  // with CommandLineToArgvW rules; the legacy raw `arguments` tail
  // is appended verbatim only when no list is given.
  std::wstring command_line = detail::quote_windows_argument(exe.value());
  if (!options.arguments_list.empty()) {
    for (const std::string& arg : options.arguments_list) {
      auto arg_wide = detail::utf8_to_wide(arg);
      if (!arg_wide.has_value()) {
        return qcore::result<std::unique_ptr<child_process>>::err(
            arg_wide.error());
      }
      command_line += L' ';
      command_line += detail::quote_windows_argument(arg_wide.value());
    }
  } else if (!args.value().empty()) {
    command_line += L' ';
    command_line += args.value();
  }
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  PROCESS_INFORMATION info{};
  DWORD flags = CREATE_UNICODE_ENVIRONMENT | CREATE_NO_WINDOW;
  if (job != nullptr) {
    flags |= CREATE_SUSPENDED;
  }
  // REG-264: the child's stderr (so a worker that fails closed says why) and,
  // when configured, the AppContainer attribute that puts the child inside the
  // container. Both are released on every path below, including the failures.
  HANDLE stderr_file = INVALID_HANDLE_VALUE;
  PSID container_sid = nullptr;
  std::vector<unsigned char> attribute_storage;
  LPPROC_THREAD_ATTRIBUTE_LIST attribute_list = nullptr;
  const qcore::scope_exit release_child_launch_inputs(
      [&stderr_file, &container_sid, &attribute_list]() noexcept {
        if (attribute_list != nullptr) {
          ::DeleteProcThreadAttributeList(attribute_list);
          attribute_list = nullptr;
        }
        if (container_sid != nullptr) {
          ::LocalFree(container_sid);
          container_sid = nullptr;
        }
        if (stderr_file != INVALID_HANDLE_VALUE) {
          ::CloseHandle(stderr_file);
          stderr_file = INVALID_HANDLE_VALUE;
        }
      });
  if (!options.stderr_path.empty()) {
    auto stderr_wide = detail::utf8_to_wide(options.stderr_path);
    if (!stderr_wide.has_value()) {
      return qcore::result<std::unique_ptr<child_process>>::err(
          stderr_wide.error());
    }
    SECURITY_ATTRIBUTES inherit{};
    inherit.nLength = sizeof(inherit);
    inherit.bInheritHandle = TRUE;
    stderr_file = ::CreateFileW(
        stderr_wide.value().c_str(), FILE_APPEND_DATA,
        FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, CREATE_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (stderr_file == INVALID_HANDLE_VALUE) {
      return qcore::result<std::unique_ptr<child_process>>::err(
          transport_error("child stderr file open failed", ::GetLastError()));
    }
    startup.StartupInfo.dwFlags |= STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdError = stderr_file;
    startup.StartupInfo.hStdOutput = stderr_file;
  }
  if (!options.app_container_sid.empty()) {
    auto sid_wide = detail::utf8_to_wide(options.app_container_sid);
    if (!sid_wide.has_value()) {
      return qcore::result<std::unique_ptr<child_process>>::err(
          sid_wide.error());
    }
    if (::ConvertStringSidToSidW(sid_wide.value().c_str(), &container_sid) ==
        FALSE) {
      return qcore::result<std::unique_ptr<child_process>>::err(
          transport_error("ConvertStringSidToSid failed", ::GetLastError()));
    }
    SIZE_T attribute_size = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attribute_size);
    if (attribute_size == 0) {
      return qcore::result<std::unique_ptr<child_process>>::err(
          transport_error("attribute list size failed", ::GetLastError()));
    }
    attribute_storage.assign(attribute_size, 0);
    attribute_list =
        reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attribute_storage.data());
    if (::InitializeProcThreadAttributeList(attribute_list, 1, 0,
                                            &attribute_size) == FALSE) {
      return qcore::result<std::unique_ptr<child_process>>::err(
          transport_error("InitializeProcThreadAttributeList failed",
                          ::GetLastError()));
    }
    SECURITY_CAPABILITIES capabilities{};
    capabilities.AppContainerSid = container_sid;
    capabilities.Capabilities = nullptr;
    capabilities.CapabilityCount = 0;
    capabilities.Reserved = 0;
    if (::UpdateProcThreadAttribute(
            attribute_list, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES,
            &capabilities, sizeof(capabilities), nullptr, nullptr) == FALSE) {
      return qcore::result<std::unique_ptr<child_process>>::err(
          transport_error("UpdateProcThreadAttribute failed",
                          ::GetLastError()));
    }
    startup.lpAttributeList = attribute_list;
    flags |= EXTENDED_STARTUPINFO_PRESENT;
  }
  const BOOL inherit_handles =
      stderr_file != INVALID_HANDLE_VALUE ? TRUE : FALSE;
  const BOOL created = ::CreateProcessW(
      exe.value().c_str(), command_line.data(), nullptr, nullptr,
      inherit_handles, flags, env_block.data(), nullptr, &startup.StartupInfo,
      &info);
  if (created == FALSE) {
    return qcore::result<std::unique_ptr<child_process>>::err(
        transport_error("CreateProcess failed", ::GetLastError()));
  }
  if (job != nullptr) {
    // IPC-07: assign via the PROCESS_INFORMATION handle directly —
    // no PID reopen between CreateProcessW and assignment.
    const auto assigned = job->assign_process_handle(info.hProcess);
    if (!assigned.has_value()) {
      ::TerminateProcess(info.hProcess, 1);
      ::CloseHandle(info.hThread);
      ::CloseHandle(info.hProcess);
      return qcore::result<std::unique_ptr<child_process>>::err(
          assigned.error());
    }
    if (::ResumeThread(info.hThread) == static_cast<DWORD>(-1)) {
      const DWORD error = ::GetLastError();
      ::TerminateProcess(info.hProcess, 1);
      ::CloseHandle(info.hThread);
      ::CloseHandle(info.hProcess);
      return qcore::result<std::unique_ptr<child_process>>::err(
          transport_error("ResumeThread failed", error));
    }
  }
  ::CloseHandle(info.hThread);
  auto child = std::unique_ptr<child_process>(new child_process());
  child->impl_ = std::make_unique<impl>();
  child->impl_->process = info.hProcess;
  child->impl_->pid = info.dwProcessId;
  return qcore::result<std::unique_ptr<child_process>>::ok(std::move(child));
}

child_process::~child_process() { close(); }

std::uint32_t child_process::pid() const noexcept { return impl_->pid; }

qcore::result<first_frame_grant> child_process::grant_first_frame(
    first_frame_handles handles) {
  if (!is_running() || handles.read_only_input == nullptr ||
      handles.writable_output == nullptr ||
      ::GetFileType(handles.read_only_input) != FILE_TYPE_DISK) {
    return qcore::result<first_frame_grant>::err(ipc_error(
        qcore::errors::kInvalidArgument, "first-frame grant needs a disk input and live worker"));
  }
  HANDLE input = nullptr;
  if (::DuplicateHandle(::GetCurrentProcess(), handles.read_only_input, impl_->process,
                        &input, FILE_READ_DATA | FILE_READ_ATTRIBUTES | SYNCHRONIZE,
                        FALSE, 0) == FALSE) {
    return qcore::result<first_frame_grant>::err(
        transport_error("could not grant read-only frame input", ::GetLastError()));
  }
  first_frame_grant grant{reinterpret_cast<std::uintptr_t>(input), 0};
  HANDLE output = nullptr;
  if (::DuplicateHandle(::GetCurrentProcess(), handles.writable_output, impl_->process,
                        &output, SECTION_MAP_WRITE, FALSE, 0) == FALSE) {
    const DWORD error = ::GetLastError();
    reclaim_unsent_first_frame(grant);
    return qcore::result<first_frame_grant>::err(
        transport_error("could not grant frame output section", error));
  }
  grant.output_section = reinterpret_cast<std::uintptr_t>(output);
  return qcore::result<first_frame_grant>::ok(grant);
}

void child_process::reclaim_unsent_first_frame(first_frame_grant grant) noexcept {
  for (const auto value : {grant.input_handle, grant.output_section}) {
    if (value == 0U) {
      continue;
    }
    HANDLE local = nullptr;
    if (::DuplicateHandle(impl_->process, handle_from_value(value),
                          ::GetCurrentProcess(), &local, 0, FALSE,
                          DUPLICATE_SAME_ACCESS | DUPLICATE_CLOSE_SOURCE) != FALSE) {
      // The duplicate exists only so the source copy in the child is
      // closed; the local one is closed immediately.
      ::CloseHandle(local);
    }
  }
}

qcore::result<std::uint32_t> child_process::wait_for_exit(
    std::chrono::milliseconds timeout) {
  const DWORD waited = ::WaitForSingleObject(
      impl_->process, detail::to_wait_ms(timeout));
  if (waited == WAIT_TIMEOUT) {
    return qcore::result<std::uint32_t>::err(
        ipc_error(errors::kIpcTimeout,
                  "timed out waiting for the child process"));
  }
  if (waited != WAIT_OBJECT_0) {
    return qcore::result<std::uint32_t>::err(
        transport_error("WaitForSingleObject failed", ::GetLastError()));
  }
  DWORD code = 0;
  if (::GetExitCodeProcess(impl_->process, &code) == FALSE) {
    return qcore::result<std::uint32_t>::err(
        transport_error("GetExitCodeProcess failed", ::GetLastError()));
  }
  return qcore::result<std::uint32_t>::ok(code);
}

bool child_process::is_running() const noexcept {
  if (impl_->process == nullptr) {
    return false;
  }
  return ::WaitForSingleObject(impl_->process, 0) == WAIT_TIMEOUT;
}

void child_process::terminate() noexcept {
  if (impl_->process != nullptr) {
    ::TerminateProcess(impl_->process, 1);
  }
}

void child_process::close() noexcept {
  if (impl_->process != nullptr) {
    // IPC-15: explicit termination on close — a still-running child
    // is terminated rather than detached as an orphan (previously
    // close() only dropped the handle). An already-exited child is
    // unaffected (TerminateProcess on a signalled handle fails
    // harmlessly; the is_running check keeps it clean).
    if (is_running()) {
      ::TerminateProcess(impl_->process, 1);
    }
    ::CloseHandle(impl_->process);
    impl_->process = nullptr;
  }
}

}  // namespace qcore::ipc
