// apps/spike-appcontainer/main.cpp — SPIKE: can the desktop host and a worker
// inside an AppContainer talk over qcore-ipc's named-pipe transport?
//
// The question is not answerable from documentation: Microsoft's AppContainer
// guidance covers UWP same-app rules, and this host is not UWP. qcore-ipc
// creates its pipe with a DACL that grants the current user SID alone
// (IPC-14, `user_only_security`), and an AppContainer process runs with the
// container SID in its token at low integrity. So the client's open has to pass
// both the DACL and the mandatory label of an object the host created at medium
// integrity, and either can refuse it.
//
// What this binary measures, one SPIKE-RESULT line per answer:
//   1. `container` - whether an AppContainer profile and SID can be created on
//      this machine at all.
//   2. `transport` - whether a child launched into that container with
//      PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES can open the host's pipe and
//      complete a write/read round trip, for three pipe security shapes:
//        a. today's DACL: GENERIC_ALL to the current user SID only;
//        b. the same plus GENERIC_ALL to the container SID;
//        c. b plus a low mandatory label (S:(ML;;NW;;;LW)).
//      a against b separates the DACL from the integrity level; b against c
//      says whether the label is what blocks the open.
//   3. `worker` - whether the real qassimz-ipc-worker.exe, launched into the
//      same container against the same pipe, gets its first frame to the host.
//
// It reports and does not assert: the spike's answer may be "no", and a "no"
// with an error code is the deliverable. It exits 0 whenever the measurements
// were taken, and 1 only when the spike could not run at all.
//
// Not measured here, and named so nobody reads this as more than it is: the
// granted input handle, the 8 MiB result section, the five FFmpeg DLLs, the
// worker's 0x800 dependent-load hardening, and anything about what a container
// protects. Those are the next increment, and they are listed in the register
// row rather than implied by a green run.
#include <windows.h>

#include <sddl.h>
#include <userenv.h>

#include <cstdio>
#include <cstring>
#include <exception>
#include <string>
#include <vector>

namespace {

constexpr wchar_t kContainerName[] = L"qcore.spike.appcontainer";
constexpr wchar_t kContainerDisplay[] = L"qcore AppContainer spike";
constexpr wchar_t kContainerDescription[] =
    L"Measures whether a worker inside an AppContainer can reach the host's "
    L"named pipe. Created and deleted by spike-appcontainer.";
constexpr DWORD kConnectTimeoutMs = 10000;
constexpr DWORD kChildExitTimeoutMs = 8000;
constexpr DWORD kWorkerFrameTimeoutMs = 15000;
constexpr DWORD kPipeBufferBytes = 65536;

// Named types for the strings that cross these functions. They are not
// decoration: three adjacent `const std::wstring&` parameters are three
// arguments that compile when swapped, and the tidy gate refuses that shape
// (bugprone-easily-swappable-parameters). A distinct type per meaning is the
// fix rather than a suppression.
struct command_line {
  std::wstring value;
};
struct file_path {
  std::wstring value;
};
struct pipe_name {
  std::wstring value;
};
struct result_file {
  std::wstring value;
};
struct identity {
  std::wstring user_sid;
  std::wstring container_sid;
};

// A result file is a path like any other, but keeping the two types apart is
// what stops a swapped argument; this is the one place they meet.
file_path path_of(const result_file& file) {
  return file_path{file.value};
}

void say(const std::string& line) {
  std::fputs(line.c_str(), stdout);
  std::fputc('\n', stdout);
  std::fflush(stdout);
}

// The JUnit capture keeps a bounded amount of text per testcase, and the
// measurement lines are the ones that must survive it: on run 49221155761 the
// spike timed out and the capture ended before a single result was printed. So
// the setup lines are held back and printed after the results, and the results
// are printed as they are measured. The ordering is the point, not the log's
// tidiness.
std::vector<std::string>& context_lines() {
  static std::vector<std::string> lines;
  return lines;
}

void say_context(const std::string& line) { context_lines().push_back(line); }

std::string to_utf8(const std::wstring& value) {
  if (value.empty()) {
    return std::string();
  }
  const int length = ::WideCharToMultiByte(
      CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()), nullptr, 0,
      nullptr, nullptr);
  if (length <= 0) {
    return std::string();
  }
  std::string out(static_cast<std::size_t>(length), '\0');
  ::WideCharToMultiByte(CP_UTF8, 0, value.c_str(),
                        static_cast<int>(value.size()), out.data(), length,
                        nullptr, nullptr);
  return out;
}

std::wstring to_wide(const char* value) {
  if (value == nullptr) {
    return std::wstring();
  }
  const int length = static_cast<int>(std::strlen(value));
  if (length <= 0) {
    return std::wstring();
  }
  const int wide_length =
      ::MultiByteToWideChar(CP_UTF8, 0, value, length, nullptr, 0);
  if (wide_length <= 0) {
    return std::wstring();
  }
  std::wstring out(static_cast<std::size_t>(wide_length), L'\0');
  ::MultiByteToWideChar(CP_UTF8, 0, value, length, out.data(), wide_length);
  return out;
}

// A Win32 error rendered the way the log needs it: the number is the finding.
std::string win32_error(const char* what, DWORD code) {
  return std::string(what) + " err=" + std::to_string(code);
}

std::wstring exe_path() {
  std::vector<wchar_t> buffer(1024);
  for (;;) {
    const DWORD written = ::GetModuleFileNameW(
        nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (written == 0) {
      return std::wstring();
    }
    if (written < buffer.size()) {
      return std::wstring(buffer.data(), written);
    }
    buffer.resize(buffer.size() * 2);
  }
}

std::wstring parent_dir(const std::wstring& path) {
  const std::wstring::size_type split = path.find_last_of(L"\\/");
  if (split == std::wstring::npos) {
    return std::wstring(L".");
  }
  return path.substr(0, split);
}

bool file_exists(const std::wstring& path) {
  const DWORD attributes = ::GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES &&
         (attributes & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool write_text_file(const file_path& path, const std::string& text) {
  HANDLE file = ::CreateFileW(path.value.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }
  DWORD written = 0;
  const BOOL ok =
      ::WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written,
                  nullptr);
  ::CloseHandle(file);
  return ok != FALSE;
}

std::string read_text_file(const file_path& path) {
  HANDLE file = ::CreateFileW(path.value.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return std::string();
  }
  std::string out;
  char buffer[512] = {};
  DWORD read = 0;
  while (::ReadFile(file, buffer, sizeof(buffer), &read, nullptr) != FALSE &&
         read > 0) {
    out.append(buffer, read);
    read = 0;
  }
  ::CloseHandle(file);
  return out;
}

// Owns the SID an AppContainer launch needs.
struct container_sid {
  PSID value = nullptr;
  bool profile_created = false;
  std::wstring text;
  container_sid() = default;
  ~container_sid() {
    if (value != nullptr) {
      ::FreeSid(value);
    }
  }
  container_sid(const container_sid&) = delete;
  container_sid& operator=(const container_sid&) = delete;
  container_sid(container_sid&&) = delete;
  container_sid& operator=(container_sid&&) = delete;
};

bool make_container(container_sid& out, std::string* detail) {
  PSID sid = nullptr;
  const HRESULT created = ::CreateAppContainerProfile(
      kContainerName, kContainerDisplay, kContainerDescription, nullptr, 0,
      &sid);
  if (SUCCEEDED(created) && sid != nullptr) {
    out.profile_created = true;
  } else {
    // A profile that already exists answers ERROR_ALREADY_EXISTS; deriving the
    // SID from the name works in that case and needs no profile ownership.
    const HRESULT derived =
        ::DeriveAppContainerSidFromAppContainerName(kContainerName, &sid);
    if (FAILED(derived) || sid == nullptr) {
      *detail = "hr_create=" + std::to_string(static_cast<long long>(created)) +
                " hr_derive=" + std::to_string(static_cast<long long>(derived));
      return false;
    }
  }
  LPWSTR text = nullptr;
  if (::ConvertSidToStringSidW(sid, &text) == FALSE || text == nullptr) {
    ::FreeSid(sid);
    *detail = win32_error("ConvertSidToStringSid failed", ::GetLastError());
    return false;
  }
  out.value = sid;
  out.text = std::wstring(text);
  ::LocalFree(text);
  return true;
}

// The current user's SID, as text: the trustee today's DACL grants.
bool current_user_sid_text(std::wstring* out, std::string* detail) {
  HANDLE token = nullptr;
  if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token) == FALSE) {
    *detail = win32_error("OpenProcessToken failed", ::GetLastError());
    return false;
  }
  DWORD size = 0;
  ::GetTokenInformation(token, TokenUser, nullptr, 0, &size);
  if (::GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0) {
    *detail = win32_error("GetTokenInformation size failed", ::GetLastError());
    ::CloseHandle(token);
    return false;
  }
  std::vector<unsigned char> storage(size);
  if (::GetTokenInformation(token, TokenUser, storage.data(), size, &size) ==
      FALSE) {
    *detail = win32_error("GetTokenInformation failed", ::GetLastError());
    ::CloseHandle(token);
    return false;
  }
  const auto* user = reinterpret_cast<const TOKEN_USER*>(storage.data());
  LPWSTR text = nullptr;
  const BOOL converted = ::ConvertSidToStringSidW(user->User.Sid, &text);
  ::CloseHandle(token);
  if (converted == FALSE || text == nullptr) {
    *detail = win32_error("ConvertSidToStringSid failed", ::GetLastError());
    return false;
  }
  *out = std::wstring(text);
  ::LocalFree(text);
  return true;
}

// Grants a directory to the current user and the container SID, inheritable, so
// a child in the container can read the exe beside it and write its report.
bool grant_directory(const file_path& path, const identity& ids,
                     std::string* detail) {
  const std::wstring sddl = L"D:(A;OICI;FA;;;" + ids.user_sid +
                            L")(A;OICI;FA;;;" + ids.container_sid + L")";
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (::ConvertStringSecurityDescriptorToSecurityDescriptorW(
          sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr) == FALSE ||
      descriptor == nullptr) {
    *detail = win32_error("ConvertStringSecurityDescriptor failed",
                          ::GetLastError());
    return false;
  }
  const BOOL ok =
      ::SetFileSecurityW(path.value.c_str(), DACL_SECURITY_INFORMATION,
                         descriptor);
  const DWORD code = ::GetLastError();
  ::LocalFree(descriptor);
  if (ok == FALSE) {
    *detail = win32_error("SetFileSecurity failed", code);
    return false;
  }
  return true;
}

// One pipe security shape. The first reproduces the product's DACL shape; the
// other two add the container SID, then the container SID plus a label.
struct pipe_shape {
  const char* label = "";
  bool grant_container = false;
  bool low_label = false;
};

HANDLE create_pipe(const pipe_name& name, const pipe_shape& shape,
                   const identity& ids, std::string* detail) {
  std::wstring sddl = L"D:(A;;GA;;;" + ids.user_sid + L")";
  if (shape.grant_container) {
    sddl += L"(A;;GA;;;" + ids.container_sid + L")";
  }
  if (shape.low_label) {
    sddl += L"S:(ML;;NW;;;LW)";
  }
  PSECURITY_DESCRIPTOR descriptor = nullptr;
  if (::ConvertStringSecurityDescriptorToSecurityDescriptorW(
          sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr) == FALSE ||
      descriptor == nullptr) {
    *detail = win32_error("pipe SDDL failed", ::GetLastError());
    return INVALID_HANDLE_VALUE;
  }
  SECURITY_ATTRIBUTES attributes{};
  attributes.nLength = sizeof(attributes);
  attributes.lpSecurityDescriptor = descriptor;
  attributes.bInheritHandle = FALSE;
  const std::wstring full = L"\\\\.\\pipe\\" + name.value;
  HANDLE pipe = ::CreateNamedPipeW(
      full.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
      PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, kPipeBufferBytes,
      kPipeBufferBytes, 0, &attributes);
  const DWORD code = ::GetLastError();
  ::LocalFree(descriptor);
  if (pipe == INVALID_HANDLE_VALUE) {
    *detail = win32_error("CreateNamedPipe failed", code);
  }
  return pipe;
}

// The worker refuses to start without its session token and the host PID in
// the environment (QASSIMZ_IPC_TOKEN, QASSIMZ_IPC_HOST_PID), so a launch that
// passes neither measures the worker's startup check rather than the
// transport. On run 49233039500 it exited 1 for exactly that reason. The
// values are a fixed token and this process's PID: the spike is not testing the
// handshake secret, only whether a container can carry the conversation.
bool make_environment_block(
    const std::vector<std::pair<std::wstring, std::wstring>>& extra,
    std::vector<wchar_t>* out, std::string* detail) {
  wchar_t* current = ::GetEnvironmentStringsW();
  if (current == nullptr) {
    *detail = win32_error("GetEnvironmentStrings failed", ::GetLastError());
    return false;
  }
  out->clear();
  const wchar_t* cursor = current;
  while (*cursor != L'\0') {
    const std::wstring entry(cursor);
    cursor += entry.size() + 1;
    bool replaced = false;
    for (const auto& item : extra) {
      const std::wstring prefix = item.first + L"=";
      if (entry.compare(0, prefix.size(), prefix) == 0) {
        replaced = true;
        break;
      }
    }
    if (!replaced) {
      out->insert(out->end(), entry.begin(), entry.end());
      out->push_back(L'\0');
    }
  }
  ::FreeEnvironmentStringsW(current);
  for (const auto& item : extra) {
    const std::wstring entry = item.first + L"=" + item.second;
    out->insert(out->end(), entry.begin(), entry.end());
    out->push_back(L'\0');
  }
  out->push_back(L'\0');
  return true;
}

bool launch_in_container(PSID container, const command_line& command,
                         const file_path& working_dir, const file_path& log_path,
                         PROCESS_INFORMATION* info, std::string* detail) {
  std::vector<std::pair<std::wstring, std::wstring>> extra_environment;
  extra_environment.emplace_back(
      L"QASSIMZ_IPC_TOKEN",
      L"00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff");
  extra_environment.emplace_back(
      L"QASSIMZ_IPC_HOST_PID",
      std::to_wstring(static_cast<unsigned long>(::GetCurrentProcessId())));
  std::vector<wchar_t> environment;
  if (!make_environment_block(extra_environment, &environment, detail)) {
    return false;
  }
  // The child's stderr carries the reason it stopped, and a worker that exits
  // before connecting is exactly the case this spike has to explain.
  SECURITY_ATTRIBUTES inherit{};
  inherit.nLength = sizeof(inherit);
  inherit.bInheritHandle = TRUE;
  HANDLE log_file = ::CreateFileW(log_path.value.c_str(), FILE_APPEND_DATA,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                  nullptr);
  SIZE_T storage_size = 0;
  ::InitializeProcThreadAttributeList(nullptr, 1, 0, &storage_size);
  if (storage_size == 0) {
    *detail = win32_error("attribute list size failed", ::GetLastError());
    return false;
  }
  std::vector<unsigned char> storage(storage_size);
  auto* attributes =
      reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
  if (::InitializeProcThreadAttributeList(attributes, 1, 0, &storage_size) ==
      FALSE) {
    *detail = win32_error("InitializeProcThreadAttributeList failed",
                          ::GetLastError());
    return false;
  }
  SECURITY_CAPABILITIES capabilities{};
  capabilities.AppContainerSid = container;
  capabilities.Capabilities = nullptr;
  capabilities.CapabilityCount = 0;
  capabilities.Reserved = 0;
  if (::UpdateProcThreadAttribute(attributes, 0,
                                  PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES,
                                  &capabilities, sizeof(capabilities), nullptr,
                                  nullptr) == FALSE) {
    *detail =
        win32_error("UpdateProcThreadAttribute failed", ::GetLastError());
    ::DeleteProcThreadAttributeList(attributes);
    return false;
  }
  STARTUPINFOEXW startup{};
  startup.StartupInfo.cb = sizeof(startup);
  startup.lpAttributeList = attributes;
  BOOL inherit_handles = FALSE;
  if (log_file != INVALID_HANDLE_VALUE) {
    startup.StartupInfo.dwFlags |= STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdOutput = log_file;
    startup.StartupInfo.hStdError = log_file;
    startup.StartupInfo.hStdInput = log_file;
    inherit_handles = TRUE;
  }
  std::vector<wchar_t> mutable_command(command.value.begin(),
                                       command.value.end());
  mutable_command.push_back(L'\0');
  const BOOL created = ::CreateProcessW(
      nullptr, mutable_command.data(), nullptr, nullptr, inherit_handles,
      EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT,
      environment.data(), working_dir.value.c_str(), &startup.StartupInfo,
      info);
  const DWORD code = ::GetLastError();
  if (log_file != INVALID_HANDLE_VALUE) {
    ::CloseHandle(log_file);
  }
  ::DeleteProcThreadAttributeList(attributes);
  if (created == FALSE) {
    *detail = win32_error("CreateProcess failed", code);
    return false;
  }
  return true;
}

// The host side of the exchange. Overlapped with explicit waits rather than a
// blocking thread: on run 49221155761 the first version blocked a helper thread
// in ConnectNamedPipe for a client that never arrived, closing the handle did
// not unblock it, and the test died on its 180 s timeout having printed only
// its setup lines. Every step here has its own deadline and cancels cleanly.
struct exchange {
  bool connected = false;
  DWORD connect_error = 0;
  bool read = false;
  DWORD read_error = 0;
  DWORD bytes_read = 0;
  bool wrote = false;
  DWORD write_error = 0;
  bool timed_out = false;
};

// One overlapped operation's outcome, as a value rather than two out-pointers:
// `DWORD* transferred, DWORD* error` is two adjacent parameters of the same type
// that compile when swapped, which the tidy gate refuses by name.
struct io_result {
  bool ok = false;
  DWORD error = 0;
  DWORD transferred = 0;
};

io_result overlapped_io(HANDLE pipe, OVERLAPPED* overlapped, DWORD timeout,
                        bool is_read, void* buffer, DWORD length) {
  io_result out;
  ::ResetEvent(overlapped->hEvent);
  const BOOL started =
      is_read ? ::ReadFile(pipe, buffer, length, nullptr, overlapped)
              : ::WriteFile(pipe, buffer, length, nullptr, overlapped);
  if (started == FALSE) {
    const DWORD code = ::GetLastError();
    if (code != ERROR_IO_PENDING) {
      out.error = code;
      return out;
    }
  }
  const DWORD waited = ::WaitForSingleObject(overlapped->hEvent, timeout);
  if (waited != WAIT_OBJECT_0) {
    out.error = (waited == WAIT_TIMEOUT) ? ERROR_TIMEOUT : ::GetLastError();
    ::CancelIoEx(pipe, overlapped);
    return out;
  }
  DWORD count = 0;
  if (::GetOverlappedResult(pipe, overlapped, &count, FALSE) == FALSE) {
    out.error = ::GetLastError();
    return out;
  }
  out.ok = true;
  out.transferred = count;
  return out;
}

void run_exchange(HANDLE pipe, DWORD timeout, exchange* state) {
  OVERLAPPED overlapped{};
  overlapped.hEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (overlapped.hEvent == nullptr) {
    state->connect_error = ::GetLastError();
    return;
  }
  ::ResetEvent(overlapped.hEvent);
  if (::ConnectNamedPipe(pipe, &overlapped) == FALSE) {
    const DWORD code = ::GetLastError();
    if (code == ERROR_PIPE_CONNECTED) {
      state->connected = true;
    } else if (code == ERROR_IO_PENDING) {
      const DWORD waited = ::WaitForSingleObject(overlapped.hEvent, timeout);
      if (waited == WAIT_OBJECT_0) {
        DWORD count = 0;
        if (::GetOverlappedResult(pipe, &overlapped, &count, FALSE) == FALSE) {
          state->connect_error = ::GetLastError();
        } else {
          state->connected = true;
        }
      } else {
        state->timed_out = waited == WAIT_TIMEOUT;
        state->connect_error =
            state->timed_out ? ERROR_TIMEOUT : ::GetLastError();
        ::CancelIoEx(pipe, &overlapped);
      }
    } else {
      state->connect_error = code;
    }
  } else {
    state->connected = true;
  }
  if (!state->connected) {
    ::CloseHandle(overlapped.hEvent);
    return;
  }
  char buffer[128] = {};
  const io_result greeting = overlapped_io(pipe, &overlapped, timeout, true,
                                           buffer, sizeof(buffer) - 1);
  if (!greeting.ok) {
    state->read_error = greeting.error;
    state->timed_out = greeting.error == ERROR_TIMEOUT;
    ::CloseHandle(overlapped.hEvent);
    return;
  }
  state->read = true;
  state->bytes_read = greeting.transferred;
  char acknowledgement[] = "ack\n";
  const io_result written =
      overlapped_io(pipe, &overlapped, timeout, false, acknowledgement,
                    sizeof(acknowledgement) - 1);
  if (!written.ok) {
    state->write_error = written.error;
    state->timed_out = written.error == ERROR_TIMEOUT;
    ::CloseHandle(overlapped.hEvent);
    return;
  }
  state->wrote = true;
  ::CloseHandle(overlapped.hEvent);
}

// Child mode: open the pipe, greet, read the acknowledgement, and write the
// same lines to a file the host can read when the pipe itself is refused.
int run_child(const pipe_name& pipe, const result_file& result) {
  std::string lines;
  const std::wstring full = L"\\\\.\\pipe\\" + pipe.value;
  HANDLE handle = ::CreateFileW(full.c_str(), GENERIC_READ | GENERIC_WRITE, 0,
                                nullptr, OPEN_EXISTING, 0, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    lines = "child_pipe_open " + win32_error("failed", ::GetLastError()) + "\n";
  } else {
    lines = "child_pipe_open ok\n";
    const char greeting[] = "hello\n";
    DWORD written = 0;
    if (::WriteFile(handle, greeting, sizeof(greeting) - 1, &written, nullptr) ==
        FALSE) {
      lines +=
          "child_pipe_write " + win32_error("failed", ::GetLastError()) + "\n";
    } else {
      lines += "child_pipe_write ok\n";
      char buffer[128] = {};
      DWORD read = 0;
      if (::ReadFile(handle, buffer, sizeof(buffer) - 1, &read, nullptr) ==
          FALSE) {
        lines +=
            "child_pipe_read " + win32_error("failed", ::GetLastError()) + "\n";
      } else {
        lines += "child_pipe_read ok bytes=" + std::to_string(read) + "\n";
      }
    }
    ::CloseHandle(handle);
  }
  if (!write_text_file(path_of(result), lines)) {
    lines += "child_result_file " +
             win32_error("failed", ::GetLastError()) + "\n";
  }
  say("SPIKE-CHILD " + lines);
  return 0;
}

std::wstring make_pipe_name(const wchar_t* tag) {
  const DWORD pid = ::GetCurrentProcessId();
  return std::wstring(L"qcore-spike-") + tag + L"-" + std::to_wstring(pid);
}

// Runs one pipe shape end to end and prints its result line.
void measure_shape(const pipe_shape& shape, const container_sid& container,
                   const identity& ids, const file_path& work_dir,
                   const result_file& result) {
  std::string detail;
  const pipe_name pipe{make_pipe_name(to_wide(shape.label).c_str())};
  HANDLE handle = create_pipe(pipe, shape, ids, &detail);
  if (handle == INVALID_HANDLE_VALUE) {
    say("SPIKE-RESULT transport shape=" + std::string(shape.label) +
        " pipe_created=false " + detail);
    return;
  }
  const command_line command{L"\"" + exe_path() + L"\" --child \"" + pipe.value +
                             L"\" \"" + result.value + L"\""};
  PROCESS_INFORMATION child{};
  const file_path child_log{work_dir.value + L"\\child-stderr.txt"};
  if (!launch_in_container(container.value, command, work_dir, child_log,
                           &child, &detail)) {
    say("SPIKE-RESULT transport shape=" + std::string(shape.label) +
        " launched=false " + detail);
    ::CloseHandle(handle);
    return;
  }
  if (child.hProcess == nullptr || child.hThread == nullptr) {
    say("SPIKE-RESULT transport shape=" + std::string(shape.label) +
        " launched=false detail=null_process_handles");
    ::CloseHandle(handle);
    return;
  }
  exchange state{};
  run_exchange(handle, kConnectTimeoutMs, &state);
  ::CloseHandle(handle);
  DWORD exit_code = 0;
  if (::WaitForSingleObject(child.hProcess, kChildExitTimeoutMs) ==
          WAIT_FAILED ||
      ::GetExitCodeProcess(child.hProcess, &exit_code) == FALSE) {
    exit_code = 0xFFFFFFFFU;
  }
  if (exit_code == STILL_ACTIVE && ::TerminateProcess(child.hProcess, 0) == FALSE) {
    exit_code = 0xFFFFFFFEU;
  }
  ::CloseHandle(child.hThread);
  ::CloseHandle(child.hProcess);

  say("SPIKE-RESULT transport shape=" + std::string(shape.label) +
      " connected=" + (state.connected ? "true" : "false") +
      " connect_err=" + std::to_string(state.connect_error) +
      " bytes=" + std::to_string(state.bytes_read) +
      " read_err=" + std::to_string(state.read_error) +
      " ack=" + (state.wrote ? "true" : "false") +
      " write_err=" + std::to_string(state.write_error) +
      " timed_out=" + (state.timed_out ? "true" : "false") +
      " child_exit=" + std::to_string(exit_code));
  if (!state.connected) {
    std::string child_lines = read_text_file(path_of(result));
    if (child_lines.size() > 200) {
      child_lines.resize(200);
    }
    if (!child_lines.empty()) {
      say("SPIKE-RESULT transport shape=" + std::string(shape.label) +
          " child_report=" + child_lines);
    }
  }
}

// Finds the worker beside the spike or in its build-tree sibling.
std::wstring find_worker() {
  const std::wstring here = parent_dir(exe_path());
  const wchar_t* candidates[] = {
      L"qassimz-ipc-worker.exe",
      L"..\\..\\bin\\qassimz-ipc-worker.exe",
      L"..\\qassimz-ipc-worker\\qassimz-ipc-worker.exe",
      L"..\\..\\qassimz-ipc-worker\\qassimz-ipc-worker.exe",
  };
  for (const wchar_t* candidate : candidates) {
    const std::wstring path = here + L"\\" + candidate;
    if (file_exists(path)) {
      return path;
    }
  }
  return std::wstring();
}

// The product question: does the real worker, inside the container, reach the
// host's pipe at all? Any bytes arriving is the answer; the protocol is not
// spoken here.
void measure_worker(const container_sid& container, const identity& ids) {
  const std::wstring worker = find_worker();
  if (worker.empty()) {
    say("SPIKE-RESULT worker staged=false detail=worker_exe_not_found");
    return;
  }
  std::string detail;
  const file_path worker_dir{parent_dir(worker)};
  if (!grant_directory(worker_dir, ids, &detail)) {
    say("SPIKE-RESULT worker staged=true grant_failed " + detail);
    return;
  }
  pipe_shape shape{};
  shape.label = "container_sid_low_label";
  shape.grant_container = true;
  shape.low_label = true;
  const pipe_name pipe{make_pipe_name(L"worker")};
  HANDLE handle = create_pipe(pipe, shape, ids, &detail);
  if (handle == INVALID_HANDLE_VALUE) {
    say("SPIKE-RESULT worker staged=true pipe_created=false " + detail);
    return;
  }
  // The worker takes the full pipe path, not the bare name: with the bare name
  // it exits 1 with "pipe_name must be a local \\\\.\\pipe\\<name> path", which is
  // what run 49237564889's stderr capture showed.
  const std::wstring full_pipe_name = L"\\\\.\\pipe\\" + pipe.value;
  const command_line command{L"\"" + worker + L"\" \"" + full_pipe_name +
                             L"\""};
  PROCESS_INFORMATION child{};
  const file_path worker_log{worker_dir.value + L"\\worker-stderr.txt"};
  if (!launch_in_container(container.value, command, worker_dir, worker_log,
                           &child, &detail)) {
    say("SPIKE-RESULT worker staged=true launched=false " + detail);
    ::CloseHandle(handle);
    return;
  }
  if (child.hProcess == nullptr || child.hThread == nullptr) {
    say("SPIKE-RESULT worker staged=true launched=false "
        "detail=null_process_handles");
    ::CloseHandle(handle);
    return;
  }
  exchange state{};
  run_exchange(handle, kWorkerFrameTimeoutMs, &state);
  ::CloseHandle(handle);
  DWORD exit_code = 0;
  if (::WaitForSingleObject(child.hProcess, kChildExitTimeoutMs) ==
          WAIT_FAILED ||
      ::GetExitCodeProcess(child.hProcess, &exit_code) == FALSE) {
    exit_code = 0xFFFFFFFFU;
  }
  if (exit_code == STILL_ACTIVE &&
      ::TerminateProcess(child.hProcess, 0) == FALSE) {
    exit_code = 0xFFFFFFFEU;
  }
  ::CloseHandle(child.hThread);
  ::CloseHandle(child.hProcess);
  std::string worker_stderr = read_text_file(worker_log);
  if (worker_stderr.size() > 200) {
    worker_stderr.resize(200);
  }
  if (!worker_stderr.empty()) {
    say("SPIKE-RESULT worker stderr=" + worker_stderr);
  }
  say("SPIKE-RESULT worker staged=true connected=" +
      std::string(state.connected ? "true" : "false") +
      " connect_err=" + std::to_string(state.connect_error) +
      " first_frame_bytes=" + std::to_string(state.bytes_read) +
      " read_err=" + std::to_string(state.read_error) +
      " timed_out=" + (state.timed_out ? "true" : "false") +
      " worker_exit=" + std::to_string(exit_code));
}

int run_spike() {
  say_context("SPIKE-RESULT environment exe=" + to_utf8(exe_path()) +
              " pid=" + std::to_string(::GetCurrentProcessId()));

  container_sid container;
  std::string detail;
  if (!make_container(container, &detail)) {
    say("SPIKE-RESULT container created=false " + detail);
    return 0;
  }
  say_context("SPIKE-RESULT container created=true profile=" +
              std::string(container.profile_created ? "created" : "derived") +
              " sid=" + to_utf8(container.text));

  std::wstring user_sid;
  if (!current_user_sid_text(&user_sid, &detail)) {
    say("SPIKE-RESULT user_sid ok=false " + detail);
    return 0;
  }
  say_context("SPIKE-RESULT user_sid ok=true sid=" + to_utf8(user_sid));
  const identity ids{user_sid, container.text};

  wchar_t temp_path[MAX_PATH] = {};
  const DWORD temp_length = ::GetTempPathW(MAX_PATH, temp_path);
  if (temp_length == 0 || temp_length >= MAX_PATH) {
    say("SPIKE-RESULT work_dir ok=false " +
        win32_error("GetTempPath failed", ::GetLastError()));
    return 0;
  }
  const file_path work_dir{std::wstring(temp_path) +
                           L"qcore-spike-appcontainer"};
  if (::CreateDirectoryW(work_dir.value.c_str(), nullptr) == FALSE &&
      ::GetLastError() != ERROR_ALREADY_EXISTS) {
    say("SPIKE-RESULT work_dir ok=false " +
        win32_error("CreateDirectory failed", ::GetLastError()));
    return 0;
  }
  // The exe's own directory has to be readable by the container or the launch
  // fails before any measurement: the child is this binary.
  const file_path exe_dir{parent_dir(exe_path())};
  if (!grant_directory(exe_dir, ids, &detail)) {
    say("SPIKE-RESULT exe_grant ok=false " + detail);
  } else {
    say_context("SPIKE-RESULT exe_grant ok=true dir=" +
                to_utf8(exe_dir.value));
  }
  if (!grant_directory(work_dir, ids, &detail)) {
    say("SPIKE-RESULT work_dir ok=false " + detail);
    return 0;
  }
  say_context("SPIKE-RESULT work_dir ok=true dir=" +
              to_utf8(work_dir.value));

  const result_file result{work_dir.value + L"\\child-report.txt"};
  const pipe_shape shapes[] = {
      {"today_user_only_dacl", false, false},
      {"plus_container_sid", true, false},
      {"plus_container_sid_low_label", true, true},
  };
  for (const pipe_shape& shape : shapes) {
    measure_shape(shape, container, ids, work_dir, result);
  }
  measure_worker(container, ids);

  if (container.profile_created) {
    const HRESULT deleted = ::DeleteAppContainerProfile(kContainerName);
    say_context("SPIKE-RESULT container cleanup=" +
                std::string(SUCCEEDED(deleted) ? "deleted" : "delete_failed") +
                " hr=" + std::to_string(static_cast<long long>(deleted)));
  }
  for (const std::string& line : context_lines()) {
    say(line);
  }
  say("SPIKE-RESULT done");
  return 0;
}

}  // namespace

// The spike talks to Win32 directly, and a throw from a std::string or a thread
// would end the process before it printed what it measured. The handlers use
// the C stdio path and build no string, because a handler that allocates can
// throw on its own - the same escape this catch exists to cover.
int main(int argc, char** argv) {
  try {
    if (argc >= 4 && argv[1] != nullptr && argv[2] != nullptr &&
        argv[3] != nullptr && std::strcmp(argv[1], "--child") == 0) {
      return run_child(pipe_name{to_wide(argv[2])},
                       result_file{to_wide(argv[3])});
    }
    return run_spike();
  } catch (const std::exception&) {
    std::fputs("SPIKE-RESULT failure exception=std::exception\n", stdout);
    std::fflush(stdout);
    return 1;
  } catch (...) {
    std::fputs("SPIKE-RESULT failure exception=unknown\n", stdout);
    std::fflush(stdout);
    return 1;
  }
}
