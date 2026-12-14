// engine/qcore-host/src/worker_supervisor.cpp — worker process
// supervision (Phase 06 Step 2). See worker_supervisor.hpp for the
// contract; docs/IPC_THREADING_CONTRACT.md for the threading rules
// this file is built around.
//
// Shape: one pump thread runs run_supervision(): launch -> connect
// -> handshake -> ping -> running, with bounded restart backoff
// between launches. The channel's own reconnect machinery is
// disabled (reconnect_max_attempts = 0): the supervisor is the
// single restart authority, so a dead worker produces exactly one
// restart decision, with the supervision_policy numbers.
//
// Launch order is forced by the transport's mandatory PID check:
// the worker must exist before the pipe server can bind its PID,
// so the child launches first and its client-side connect waits
// for the pipe to appear (WaitNamedPipe slices inside the
// worker's connect timeout).
//
// Every failure path records the real error (IPC code + message)
// into the status snapshot and the log before any restart
// decision: no silent catch, no bare return code.
#include "qcore/host/worker_supervisor.hpp"

#if defined(NDEBUG) && defined(QASSIMZ_ALLOW_UNSIGNED_WORKER)
#error "QASSIMZ_ALLOW_UNSIGNED_WORKER must never be defined in Release (NDEBUG) builds"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include <windows.h>

#include <aclapi.h>
#include <sddl.h>
#include <userenv.h>

#include "detail/utf8.hpp"
#include "qcore/error.hpp"
#include "qcore/ipc/auth.hpp"
#include "qcore/ipc/channel.hpp"
#include "qcore/ipc/process.hpp"
#include "qcore/ipc/protocol.hpp"
#include "qcore/ipc/router.hpp"
#include "qcore/ipc/transport.hpp"
#include "qcore/logging.hpp"
#include "qcore/result.hpp"
#include "qcore/security/authenticode.hpp"
#include "qcore/security/process_hardening.hpp"
#include "qcore/security/crypto.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/process_hardening.hpp"
#include "qcore/security/secret_buffer.hpp"
#include "qcore/security/signature.hpp"
#include "supervision_policy.hpp"
#include "worker_manifest.hpp"
#if defined(QASSIMZ_HAVE_WORKER_DIGEST)
// Order 52: build-generated SHA-256 pin of the worker executable
// built in this same build (cmake/WriteWorkerDigestHeader.cmake).
#include "qassimz_codec_digests.h"
#include "qassimz_worker_digest.h"
#endif

namespace qcore::host {

std::string_view worker_state_name(worker_state state) noexcept {
  switch (state) {
    case worker_state::stopped:
      return "stopped";
    case worker_state::starting:
      return "starting";
    case worker_state::running:
      return "running";
    case worker_state::restarting:
      return "restarting";
    case worker_state::failed:
      return "failed";
    case worker_state::stopping:
      return "stopping";
  }
  return "stopped";
}

namespace {

// REG-268: the codec pin this build compiled in, in the form the manifest
// check takes. Empty when the build carries none (development builds), and
// then the manifest's codec list is not checked against anything.
std::span<const qcore::security::codec_pin_entry> compiled_codec_pin() {
  static const std::vector<qcore::security::codec_pin_entry> pin = [] {
    std::vector<qcore::security::codec_pin_entry> entries;
    entries.reserve(qassimz::worker::detail::kPinnedCodecFiles.size());
    for (const auto& file : qassimz::worker::detail::kPinnedCodecFiles) {
      std::string name;
      for (const wchar_t* it = file.name; it != nullptr && *it != L'\0'; ++it) {
        const auto value = static_cast<std::uint32_t>(*it);
        name.push_back(value < 0x80U ? static_cast<char>(value) : '?');
      }
      entries.push_back(qcore::security::codec_pin_entry{std::move(name), file.digest});
    }
    return entries;
  }();
  return pin;
}

constexpr const char* kLogSource = "host.worker";
constexpr std::chrono::milliseconds kConnectSlice{250};
constexpr std::chrono::milliseconds kPumpSlice{50};
constexpr std::chrono::milliseconds kShutdownGrace{2000};
constexpr std::chrono::milliseconds kTerminateGrace{2000};
// REG-203: the bounded join in stop() (worker_supervisor::kStopDeadline) must
// not fall below the pump thread's own worst-case exit plus the slack the join
// itself needs, or stop() would report a timeout on a shutdown that was still
// making legitimate progress. Equality is the intended outcome: 6 s is exactly
// 2 s of grace plus 2 s of terminate plus 2 s of slack. An edit that shortens
// the deadline below that sum fails here, at compile time, in every Windows
// build rather than as a field timeout. This file is inside the Windows-only
// qcore-host module, so the check does not run on Linux.
constexpr std::chrono::milliseconds kStopSlack{2000};
static_assert(worker_supervisor::kStopDeadline >=
                  kShutdownGrace + kTerminateGrace + kStopSlack,
              "kStopDeadline must not fall below the worker's grace + "
              "terminate exit time plus the documented slack");

qcore::error ipc_error(int code, const std::string& message) {
  return qcore::make_error(code, message, "qcore.ipc");
}

qcore::error supervisor_error(int code, const std::string& message) {
  return qcore::make_error(code, message, kLogSource);
}

std::string hex_encode(const std::uint8_t* data, std::size_t size) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string out;
  out.resize(size * 2U);
  for (std::size_t i = 0; i < size; ++i) {
    // Cast before shifting: uint8_t promotes to signed int, and
    // bugprone-signed-bitwise (CI gate) rejects bitwise ops on
    // signed operands.
    const unsigned byte = static_cast<unsigned>(data[i]);
    out[2U * i] = kDigits[(byte >> 4U) & 0x0FU];
    out[2U * i + 1U] = kDigits[byte & 0x0FU];
  }
  return out;
}

// Token source holding the per-launch token the supervisor minted
// and handed to the worker through its environment. The channel
// re-fetches on every handshake, so the source keeps the one
// authoritative copy for the launch; it is wiped on destruction
// (the channel is destroyed first — see teardown order).
class fixed_token_source final : public qcore::ipc::token_source {
 public:
  explicit fixed_token_source(qcore::ipc::session_token token)
      : token_(token) {}
  ~fixed_token_source() override {
    qcore::security::secure_zero(token_.data(), token_.size());
  }
  fixed_token_source(const fixed_token_source&) = delete;
  fixed_token_source& operator=(const fixed_token_source&) = delete;
  fixed_token_source(fixed_token_source&&) = delete;
  fixed_token_source& operator=(fixed_token_source&&) = delete;
  qcore::result<qcore::ipc::session_token> next_token() override {
    return qcore::result<qcore::ipc::session_token>::ok(token_);
  }

 private:
  qcore::ipc::session_token token_;
};

// REG-264: the AppContainer the worker runs inside. The name is a constant and
// the SID is derived from it on every start (the profile is created if it does
// not exist), so a stale or wrong SID cannot be configured in. A profile that
// cannot be created or resolved is a launch failure: the caller must not fall
// back to an unrestricted worker, because that would ship the unsandboxed path
// exactly when the sandbox broke.
constexpr wchar_t kAppContainerName[] = L"qassimz.worker";
constexpr wchar_t kAppContainerDisplay[] = L"Qassimz worker";
constexpr wchar_t kAppContainerDescription[] =
    L"Runs the Qassimz decode worker. Created by the host at startup.";

std::string sid_to_utf8(PSID sid) {
  LPWSTR text = nullptr;
  if (::ConvertSidToStringSidW(sid, &text) == FALSE || text == nullptr) {
    return std::string();
  }
  const int length = ::WideCharToMultiByte(
      CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
  std::string out;
  if (length > 1) {
    out.resize(static_cast<std::size_t>(length - 1));
    ::WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), length, nullptr,
                          nullptr);
  }
  ::LocalFree(text);
  return out;
}

// userenv.dll is loaded explicitly rather than linked: linking it made every
// consumer of qcore-host - fontdraft among them - import userenv.dll, and the
// artifact verification refuses an import the package does not ship (run
// 49257383645: "fontdraft.exe imports DLLs that are not in the artifact:
// userenv.dll"). An explicit load from System32 keeps the import table of every
// shipped binary exactly as it was, and a missing export fails the launch the
// same way a missing profile does.
using create_app_container_profile_fn = HRESULT(WINAPI*)(
    PCWSTR, PCWSTR, PCWSTR, PSID_AND_ATTRIBUTES, DWORD, PSID*);
using derive_app_container_sid_fn = HRESULT(WINAPI*)(PCWSTR, PSID*);

struct userenv_api {
  HMODULE module = nullptr;
  create_app_container_profile_fn create_profile = nullptr;
  derive_app_container_sid_fn derive_sid = nullptr;
  ~userenv_api() {
    if (module != nullptr) {
      ::FreeLibrary(module);
    }
  }
  userenv_api() = default;
  userenv_api(const userenv_api&) = delete;
  userenv_api& operator=(const userenv_api&) = delete;
  userenv_api(userenv_api&&) = delete;
  userenv_api& operator=(userenv_api&&) = delete;
};

bool load_userenv(userenv_api* api) {
  api->module = ::LoadLibraryExW(L"userenv.dll", nullptr,
                                 LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (api->module == nullptr) {
    return false;
  }
  api->create_profile = reinterpret_cast<create_app_container_profile_fn>(
      ::GetProcAddress(api->module, "CreateAppContainerProfile"));
  api->derive_sid = reinterpret_cast<derive_app_container_sid_fn>(
      ::GetProcAddress(api->module, "DeriveAppContainerSidFromAppContainerName"));
  return api->create_profile != nullptr && api->derive_sid != nullptr;
}

qcore::result<std::string> derive_app_container_sid_text() {
  userenv_api api;
  if (!load_userenv(&api)) {
    return qcore::result<std::string>::err(supervisor_error(
        qcore::errors::kIoError,
        "userenv.dll could not be loaded from System32 or does not export the "
        "AppContainer profile functions"));
  }
  PSID sid = nullptr;
  const HRESULT created = api.create_profile(
      kAppContainerName, kAppContainerDisplay, kAppContainerDescription,
      nullptr, 0, &sid);
  if (FAILED(created) || sid == nullptr) {
    // An existing profile answers an error from Create; deriving the SID from
    // the name is the supported way to get it in that case.
    const HRESULT derived =
        api.derive_sid(kAppContainerName, &sid);
    if (FAILED(derived) || sid == nullptr) {
      return qcore::result<std::string>::err(supervisor_error(
          qcore::errors::kIoError,
          "AppContainer profile unavailable (create hr=" +
              std::to_string(static_cast<long long>(created)) + ", derive hr=" +
              std::to_string(static_cast<long long>(derived)) + ")"));
    }
  }
  std::string text = sid_to_utf8(sid);
  ::FreeSid(sid);
  if (text.empty()) {
    return qcore::result<std::string>::err(supervisor_error(
        qcore::errors::kIoError, "AppContainer SID could not be rendered"));
  }
  return qcore::result<std::string>::ok(std::move(text));
}

// REG-264: read+execute for the container on a directory, merged into the
// existing DACL so inherited entries (SYSTEM, Administrators, the tree's own
// grants) survive. Inheritance is set so the files that ship beside the worker
// are covered without walking the tree.
qcore::result<void> grant_container_read(
    const std::filesystem::path& directory, const std::string& sid_text) {
  PSID container_sid = nullptr;
  const std::wstring sid_wide(sid_text.begin(), sid_text.end());
  if (::ConvertStringSidToSidW(sid_wide.c_str(), &container_sid) == FALSE) {
    return qcore::result<void>::err(supervisor_error(
        qcore::errors::kInvalidArgument,
        "AppContainer SID could not be parsed for the directory grant"));
  }
  EXPLICIT_ACCESSW access{};
  access.grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE;
  access.grfAccessMode = SET_ACCESS;
  access.grfInheritance = SUB_CONTAINERS_AND_OBJECTS_INHERIT;
  access.Trustee.TrusteeForm = TRUSTEE_IS_SID;
  access.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
  access.Trustee.ptstrName = reinterpret_cast<LPWSTR>(container_sid);
  PACL existing = nullptr;
  PSECURITY_DESCRIPTOR previous = nullptr;
  const std::wstring wide_path = directory.wstring();
  const DWORD read_result = ::GetNamedSecurityInfoW(
      const_cast<LPWSTR>(wide_path.c_str()), SE_FILE_OBJECT,
      DACL_SECURITY_INFORMATION, nullptr, nullptr, &existing, nullptr,
      &previous);
  if (read_result != ERROR_SUCCESS) {
    ::LocalFree(container_sid);
    return qcore::result<void>::err(supervisor_error(
        qcore::errors::kIoError,
        "reading the worker directory DACL failed (win32=" +
            std::to_string(read_result) + ")"));
  }
  PACL merged = nullptr;
  const DWORD merge_result =
      ::SetEntriesInAclW(1, &access, existing, &merged);
  ::LocalFree(container_sid);
  if (previous != nullptr) {
    ::LocalFree(previous);
  }
  if (merge_result != ERROR_SUCCESS) {
    return qcore::result<void>::err(supervisor_error(
        qcore::errors::kIoError,
        "merging the container trustee into the worker directory DACL failed "
        "(win32=" +
            std::to_string(merge_result) + ")"));
  }
  const DWORD set_result = ::SetNamedSecurityInfoW(
      const_cast<LPWSTR>(wide_path.c_str()), SE_FILE_OBJECT,
      DACL_SECURITY_INFORMATION, nullptr, nullptr, merged, nullptr);
  ::LocalFree(merged);
  if (set_result != ERROR_SUCCESS) {
    return qcore::result<void>::err(supervisor_error(
        qcore::errors::kIoError,
        "applying the container trustee to the worker directory failed "
        "(win32=" +
            std::to_string(set_result) + ")"));
  }
  return qcore::result<void>::ok();
}

// REG-264: where the worker's stderr goes. A worker that fails closed and says
// why is the difference between a diagnosis and a blind round; the file lives
// in the temp directory so it is writable whatever the install location is.
qcore::result<std::string> worker_stderr_path() {
  std::vector<wchar_t> buffer(MAX_PATH);
  for (;;) {
    const DWORD length =
        ::GetTempPathW(static_cast<DWORD>(buffer.size()), buffer.data());
    if (length == 0) {
      return qcore::result<std::string>::err(supervisor_error(
          qcore::errors::kIoError, "GetTempPath failed"));
    }
    if (length < buffer.size()) {
      break;
    }
    buffer.resize(static_cast<std::size_t>(length) + 1);
  }
  const std::filesystem::path path =
      std::filesystem::path(std::wstring(buffer.data())) /
      L"qassimz-worker-stderr.log";
  return detail::path_to_utf8(path);
}

qcore::result<std::filesystem::path> derive_worker_exe() {
  std::vector<wchar_t> buffer(4096, L'\0');
  const DWORD length =
      ::GetModuleFileNameW(nullptr, buffer.data(),
                           static_cast<DWORD>(buffer.size()));
  if (length == 0 || length >= buffer.size()) {
    return qcore::result<std::filesystem::path>::err(supervisor_error(
        qcore::errors::kInternal,
        "could not resolve the host executable path for the worker"));
  }
  const std::filesystem::path exe(
      std::wstring(buffer.data(), static_cast<std::size_t>(length)));
  return qcore::result<std::filesystem::path>::ok(
      exe.parent_path() / "qassimz-ipc-worker.exe");
}

qcore::result<std::string> make_pipe_name() {
  qcore::ipc::cng_token_source cng;
  auto token = cng.next_token();
  if (!token.has_value()) {
    return qcore::result<std::string>::err(token.error());
  }
  const qcore::ipc::session_token bytes = token.value();
  return qcore::result<std::string>::ok(
      "\\\\.\\pipe\\qassimz-ipc-" + hex_encode(bytes.data(), 8U));
}

// Deterministic pipe suffix from the host identity seed:
// hex(SHA-256(seed || launch_counter_le64))[0..16]. The counter
// makes every launch's pipe name distinct even though the seed
// is stable across restarts; the seed keeps the name
// unpredictable to anyone who does not hold the host identity
// secret.
qcore::result<std::string> make_seeded_pipe_name(
    std::span<const std::uint8_t> seed, std::uint64_t launch_counter) {
  std::vector<std::uint8_t> input(seed.begin(), seed.end());
  for (unsigned int shift = 0; shift < 64U; shift += 8U) {
    input.push_back(static_cast<std::uint8_t>(
        (launch_counter >> shift) & 0xFFULL));
  }
  const qcore::result<qcore::security::sha256_digest> digest =
      qcore::security::sha256(input);
  if (!digest.has_value()) {
    return qcore::result<std::string>::err(digest.error());
  }
  return qcore::result<std::string>::ok(
      "\\\\.\\pipe\\qassimz-ipc-" +
      hex_encode(digest.value().data(), 8U));
}

#if !defined(QASSIMZ_ALLOW_UNSIGNED_WORKER)
// Bounded whole-file read for pre-launch verification. Missing
// files are named (the user-visible error must say WHICH file
// the signed-worker gate needs); oversize files are rejected
// before allocation.
qcore::result<std::vector<std::uint8_t>> read_file_bounded(
    const std::filesystem::path& path, std::uint64_t max_bytes,
    const char* display_name) {
  std::error_code ec;
  const std::uint64_t size = std::filesystem::file_size(path, ec);
  if (ec) {
    return qcore::result<std::vector<std::uint8_t>>::err(supervisor_error(
        qcore::errors::kNotFound,
        std::string(display_name) + " is missing or unreadable"));
  }
  if (size > max_bytes) {
    return qcore::result<std::vector<std::uint8_t>>::err(supervisor_error(
        qcore::errors::kInvalidArgument,
        std::string(display_name) + " exceeds the size limit"));
  }
  std::ifstream in(path, std::ios::binary);
  if (!in) {
    return qcore::result<std::vector<std::uint8_t>>::err(supervisor_error(
        qcore::errors::kNotFound,
        std::string(display_name) + " is missing or unreadable"));
  }
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
  if (size > 0) {
    in.read(reinterpret_cast<char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
    if (!in) {
      return qcore::result<std::vector<std::uint8_t>>::err(
          supervisor_error(qcore::errors::kIoError,
                           std::string("could not read ") +
                               display_name));
    }
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(bytes));
}

// Reads an already-open read-only handle (bounded by max_bytes) so the
// verified bytes come from the exact pinned file object rather than a
// second path open.
qcore::result<std::vector<std::uint8_t>> read_handle_bounded(
    const qcore::security::unique_file_handle& handle,
    std::uint64_t max_bytes, const char* display_name) {
  HANDLE raw = static_cast<HANDLE>(handle.native_handle());
  LARGE_INTEGER file_size{};
  if (::GetFileSizeEx(raw, &file_size) == FALSE || file_size.QuadPart < 0) {
    return qcore::result<std::vector<std::uint8_t>>::err(supervisor_error(
        qcore::errors::kIoError,
        std::string("could not query size of ") + display_name));
  }
  const auto size = static_cast<std::uint64_t>(file_size.QuadPart);
  if (size > max_bytes) {
    return qcore::result<std::vector<std::uint8_t>>::err(supervisor_error(
        qcore::errors::kInvalidArgument,
        std::string(display_name) + " exceeds the size limit"));
  }
  LARGE_INTEGER zero{};
  if (::SetFilePointerEx(raw, zero, nullptr, FILE_BEGIN) == FALSE) {
    return qcore::result<std::vector<std::uint8_t>>::err(supervisor_error(
        qcore::errors::kIoError,
        std::string("could not rewind ") + display_name));
  }
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
  std::size_t offset = 0;
  while (offset < bytes.size()) {
    const std::size_t remaining = bytes.size() - offset;
    const DWORD chunk =
        static_cast<DWORD>(remaining > 0x40000000U ? 0x40000000U : remaining);
    DWORD got = 0;
    if (::ReadFile(raw, bytes.data() + offset, chunk, &got, nullptr) == FALSE) {
      return qcore::result<std::vector<std::uint8_t>>::err(supervisor_error(
          qcore::errors::kIoError,
          std::string("could not read ") + display_name));
    }
    if (got == 0) {
      break;
    }
    offset += static_cast<std::size_t>(got);
  }
  if (offset != bytes.size()) {
    return qcore::result<std::vector<std::uint8_t>>::err(supervisor_error(
        qcore::errors::kIoError,
        std::string("short read on ") + display_name));
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(bytes));
}

// Strips the \\?\ drive prefix from GetFinalPathNameByHandleW output when
// it is a standard drive-letter path (CreateProcessW accepts standard paths
// reliably), preserving \\?\ for long or non-drive paths.
std::filesystem::path normalize_launch_path(
    const std::filesystem::path& final_path) {
  const std::wstring& native = final_path.native();
  if (native.size() > 6U && native.rfind(L"\\\\?\\", 0) == 0 &&
      native[5] == L':' &&
      ((native[4] >= L'A' && native[4] <= L'Z') ||
       (native[4] >= L'a' && native[4] <= L'z')) &&
      native.size() - 4U < MAX_PATH) {
    return std::filesystem::path(native.substr(4U));
  }
  return final_path;
}
#endif

#ifdef QASSIMZ_TESTING
struct deferred_delete_tracker {
  std::mutex mutex;
  std::condition_variable cv;
  std::size_t active = 0;
};

deferred_delete_tracker& deferred_tracker() {
  static deferred_delete_tracker instance;
  return instance;
}

void deferred_deletions_begin() {
  deferred_delete_tracker& tracker = deferred_tracker();
  std::lock_guard<std::mutex> lock(tracker.mutex);
  ++tracker.active;
}

std::atomic<std::uint64_t> g_deferred_notify_errors{0};

void deferred_deletions_end() noexcept {
  try {
    deferred_delete_tracker& tracker = deferred_tracker();
    {
      std::lock_guard<std::mutex> lock(tracker.mutex);
      if (tracker.active > 0) {
        --tracker.active;
      }
    }
    tracker.cv.notify_all();
  } catch (...) {
    // Count any unexpected failure so cleanup never terminates and
    // never silently swallows in an empty catch block.
    g_deferred_notify_errors.fetch_add(1, std::memory_order_relaxed);
  }
}
#endif

}  // namespace

struct worker_supervisor::impl {
  struct call_command {
    std::string type;
    std::vector<std::uint8_t> payload;
    call_callback callback;
    std::optional<frame_io> frame;
  };
  struct pending_call {
    enum class kind : std::uint8_t { user, ping, shutdown };
    kind call_kind = kind::user;
    call_callback callback;  // user calls only
  };
  struct launch_outcome {
    bool stop = false;
    // Terminal failure (pre-launch binary verification): the
    // failure is deterministic for this exe/manifest pair, so
    // retrying would only burn the restart budget. Supervision
    // goes straight to failed without consuming a restart.
    bool terminal = false;
    // How long the connection stayed up (0 when it never
    // connected): the policy turns this into the stability
    // decision, keeping the arithmetic in one place.
    std::chrono::milliseconds connected_for{0};
  };

  explicit impl(worker_supervisor_options supervisor_options)
      : options(std::move(supervisor_options)) {
    policy.max_restarts = options.max_restarts;
    policy.base_delay = options.restart_base_delay;
    policy.max_delay = options.restart_max_delay;
    policy.stability_period = options.stability_period;
  }

  impl(const impl&) = delete;
  impl& operator=(const impl&) = delete;
  impl(impl&&) = delete;
  impl& operator=(impl&&) = delete;

  ~impl() {
    // The public destructor stops first; this is the last-resort
    // join so a thread can never outlive the impl.
    stop_requested.store(true, std::memory_order_release);
    wake.notify_all();
    if (thread.joinable()) {
      if (std::this_thread::get_id() ==
          pump_thread_id.load(std::memory_order_acquire)) {
        thread.detach();
      } else {
        thread.join();
      }
    }
  }

  // ---- logging (best effort, never throws into the pump loop) ----
  void log(qcore::logging::level severity, const std::string& message,
           std::vector<qcore::logging::field> fields = {}) {
    if (options.logger == nullptr) {
      return;
    }
    try {
      options.logger->log(severity, message, kLogSource,
                          std::move(fields));
    } catch (...) {
      // Logging must never take the pump thread down. The failure
      // is counted, not silently swallowed: a supervisor whose
      // log sink throws leaves evidence in dropped_log_lines.
      dropped_log_lines.fetch_add(1, std::memory_order_relaxed);
    }
  }

  // ---- status publication (any thread reads, pump thread writes) --
  void publish_state(worker_state state) {
    {
      std::lock_guard<std::mutex> lock(mutex);
      snapshot.state = state;
    }
    wake.notify_all();
  }

  void publish_pid(std::uint32_t pid) {
    std::lock_guard<std::mutex> lock(mutex);
    snapshot.worker_pid = pid;
  }

  void publish_restart_count() {
    std::lock_guard<std::mutex> lock(mutex);
    snapshot.restart_count = restart_count;
  }

  // Records the failure that ended a launch: status + log, before
  // any restart decision reads it.
  void record_error(const qcore::error& error) {
    {
      std::lock_guard<std::mutex> lock(mutex);
      snapshot.last_error = error;
    }
    log(qcore::logging::level::warning, "worker failure",
        {{"code", std::to_string(error.code)},
         {"error", error.message}});
    wake.notify_all();
  }

  // ---- mailbox ---------------------------------------------------
  void safe_invoke(call_callback& callback,
                   qcore::result<std::vector<std::uint8_t>> outcome) {
    if (!callback) {
      return;
    }
    try {
      callback(std::move(outcome));
    } catch (...) {
      log(qcore::logging::level::warning,
          "worker call callback threw; outcome dropped");
    }
  }

  std::deque<call_command> take_mailbox() {
    std::lock_guard<std::mutex> lock(mutex);
    std::deque<call_command> taken;
    taken.swap(mailbox);
    return taken;
  }

  void fail_queued_calls_with(const std::string& reason) {
    std::deque<call_command> queued = take_mailbox();
    for (call_command& command : queued) {
      safe_invoke(command.callback,
                  qcore::result<std::vector<std::uint8_t>>::err(ipc_error(
                      qcore::ipc::errors::kIpcNotConnected, reason)));
    }
  }

  // Calls queued while the worker is not running fail fast with a
  // named error instead of waiting out a restart backoff.
  void fail_queued_calls() {
    fail_queued_calls_with("worker is not running");
  }

  void drain_mailbox_send(qcore::ipc::channel& chan, qcore::ipc::child_process& child) {
    std::deque<call_command> queued = take_mailbox();
    for (call_command& command : queued) {
      if (stop_seen()) {
        safe_invoke(command.callback,
                    qcore::result<std::vector<std::uint8_t>>::err(ipc_error(
                        qcore::ipc::errors::kIpcNotConnected,
                        "worker supervisor is shutting down")));
        continue;
      }
      std::optional<qcore::ipc::first_frame_grant> grant;
      if (command.frame.has_value()) {
        auto& io = *command.frame;
        // Allocate the payload before granting handles, so a local
        // allocation failure cannot leave a remote grant behind.
        command.payload.resize(16U);
        auto result = child.grant_first_frame(
            {io.input->native_handle(), io.output->native_handle()});
        if (!result.has_value()) {
          safe_invoke(command.callback,
                      qcore::result<std::vector<std::uint8_t>>::err(result.error()));
          continue;
        }
        grant = result.value();
        const auto bytes = qcore::ipc::encode_first_frame_grant(*grant);
        std::ranges::copy(bytes, command.payload.begin());
      }
      auto sent = chan.send_request(std::move(command.type),
                                    std::move(command.payload));
      if (!sent.has_value()) {
        if (grant.has_value()) {
          child.reclaim_unsent_first_frame(*grant);
        }
        safe_invoke(command.callback,
                    qcore::result<std::vector<std::uint8_t>>::err(
                        sent.error()));
        continue;
      }
      pending[sent.value()] =
          pending_call{pending_call::kind::user,
                       std::move(command.callback)};
    }
  }

  // ---- channel response routing (pump thread only) ---------------
  // Takes the outcome by value (the channel's callback shape) and
  // moves the payload out of it: no payload copy on the hot path.
  void on_response(std::uint64_t id,
                   qcore::result<qcore::ipc::envelope> outcome) {
    try {
      const auto found = pending.find(id);
      if (found == pending.end()) {
        return;  // the channel guarantees known ids; defensive
      }
      pending_call entry = std::move(found->second);
      pending.erase(found);
      switch (entry.call_kind) {
        case pending_call::kind::ping:
          ping_done = true;
          if (outcome.has_value()) {
            ping_reply = std::move(outcome).take_value().payload;
          } else {
            ping_error = outcome.error();
          }
          return;
        case pending_call::kind::shutdown:
          shutdown_done = true;
          return;
        case pending_call::kind::user:
          if (outcome.has_value()) {
            safe_invoke(entry.callback,
                        qcore::result<std::vector<std::uint8_t>>::ok(
                            std::move(outcome).take_value().payload));
          } else {
            safe_invoke(entry.callback,
                        qcore::result<std::vector<std::uint8_t>>::err(
                            outcome.error()));
          }
          return;
      }
    } catch (...) {
      log(qcore::logging::level::warning,
          "worker response routing failed");
    }
  }

  // ---- failure causes --------------------------------------------
  // D-44: report a worker exit only when wait_for_exit(0ms) confirms
  // one, and name the phase where it occurred so launch, connect, and
  // handshake failures are never conflated with an exit that did not
  // happen.
  qcore::error worker_exit_error(qcore::ipc::child_process& child,
                                 std::string_view phase) {
    const auto exit = child.wait_for_exit(std::chrono::milliseconds{0});
    if (exit.has_value()) {
      std::string message = "worker process exited ";
      message += phase;
      message += " (exit code " + std::to_string(exit.value()) + ")";
      return ipc_error(qcore::ipc::errors::kIpcNotConnected, message);
    }
    std::string message = "worker process status unavailable ";
    message += phase;
    message += ": " + exit.error().message;
    return ipc_error(qcore::ipc::errors::kIpcNotConnected, message);
  }

  // ---- teardown ----------------------------------------------------
  // Ordered: channel close (in-flight calls fail exactly once) ->
  // transport close -> worker exit (graceful wait first when a
  // shutdown was requested, terminate otherwise) -> pid cleared.
  // The channel/transport objects themselves destruct after this
  // returns, transport before channel by declaration order in
  // run_one_launch. The job handle closes in pump_main (after the
  // last launch), killing anything still assigned.
  //
  // On a failure teardown (stop not requested) `restarting` is
  // published BEFORE the channel closes: chan->close() fires the
  // pending callbacks synchronously, and a status() read from
  // inside one of those callbacks must never observe the stale
  // `running` snapshot (with the pid about to clear) — the launch
  // has already failed at that point. The stop path publishes
  // `stopping` itself (stop_sequence) and is exempt.
  void teardown_launch(qcore::ipc::channel* chan,
                       qcore::ipc::named_pipe_transport* transport,
                       qcore::ipc::child_process* child,
                       bool graceful_wait) {
    if (!stop_seen()) {
      publish_state(worker_state::restarting);
    }
    if (chan != nullptr) {
      chan->close();
    }
    if (transport != nullptr) {
      transport->close();
    }
    if (child != nullptr && child->is_running()) {
      if (graceful_wait) {
        const auto exit = child->wait_for_exit(kShutdownGrace);
        if (!exit.has_value()) {
          child->terminate();
          static_cast<void>(child->wait_for_exit(kTerminateGrace));
        }
      } else {
        child->terminate();
        static_cast<void>(child->wait_for_exit(kTerminateGrace));
      }
    }
    publish_pid(0);
  }

  // Graceful stop while connected: ask the worker to shut down
  // (bounded grace), then the ordered teardown.
  void stop_sequence(qcore::ipc::channel& chan,
                     qcore::ipc::named_pipe_transport& transport,
                     qcore::ipc::child_process& child) {
    publish_state(worker_state::stopping);
    fail_queued_calls_with("worker supervisor is shutting down");
    if (chan.state() == qcore::ipc::channel_state::connected) {
      shutdown_done = false;
      auto sent = chan.send_request("worker.shutdown", {});
      if (sent.has_value()) {
        pending[sent.value()] =
            pending_call{pending_call::kind::shutdown, call_callback{}};
        const auto deadline =
            std::chrono::steady_clock::now() + kShutdownGrace;
        while (!shutdown_done && child.is_running() &&
               std::chrono::steady_clock::now() < deadline) {
          const auto pumped = transport.pump();
          if (!pumped.has_value()) {
            break;
          }
        }
      }
    }
    teardown_launch(&chan, &transport, &child, true);
  }

  bool stop_seen() const noexcept {
    return stop_requested.load(std::memory_order_acquire);
  }

  // ---- pre-launch binary verification (Phase 06 Step 3) --------
  // Order 52 trust decision first: the worker is trusted when
  // its SHA-256 matches the content pin (build-generated, or
  // injected via options) OR when Authenticode vouches for it
  // with the pinned signer thumbprint — a certificate is an
  // alternative, never a requirement. Then the signed manifest
  // (is this exact exe the one the pinned Ed25519 key vouched
  // for, at a version the rollback guard accepts). Any failure
  // is terminal for the launch: the worker never spawns. Runs on
  // the pump thread; the exe read is bounded (256 MiB sanity cap).
  struct verified_worker_launch {
    qcore::security::unique_file_handle pinned_handle;
    std::filesystem::path launch_path;
  };

  qcore::result<verified_worker_launch> verify_worker_before_launch() {
#if defined(QASSIMZ_ALLOW_UNSIGNED_WORKER)
    // Order 52 development override (never in a release build —
    // CMake refuses the option in release configurations): skip
    // every trust check, loudly, once.
    if (!unsigned_warning_logged) {
      unsigned_warning_logged = true;
      log(qcore::logging::level::warning,
          "UNSIGNED worker accepted: QASSIMZ_ALLOW_UNSIGNED_WORKER "
          "development override is compiled in; worker trust "
          "checks are SKIPPED");
    }
    return qcore::result<verified_worker_launch>::ok(
        verified_worker_launch{{}, worker_exe});
#else
    // D-10: a stop requested during verification must not wait
    // for the whole chain — check between steps and bail out.
    const auto stop_bail = [this]() -> qcore::result<void> {
      if (stop_seen()) {
        return qcore::result<void>::err(supervisor_error(
            qcore::ipc::errors::kIpcNotConnected,
            "worker verification aborted: stop requested"));
      }
      return qcore::result<void>::ok();
    };
    if (const auto bail = stop_bail(); !bail.has_value()) {
      return qcore::result<verified_worker_launch>::err(bail.error());
    }
    // Pin the worker executable with FILE_SHARE_READ only (no write or
    // delete sharing, no reparse points) and hold the handle open across
    // verification and child_process::launch so the verified binary cannot
    // be modified, renamed, or swapped before CreateProcessW maps it.
    qcore::security::open_file_options pin_opts;
    pin_opts.access = qcore::security::file_access::read;
    pin_opts.share = qcore::security::file_share::read;
    auto pinned = qcore::security::open_file_no_reparse(worker_exe, pin_opts);
    if (!pinned.has_value()) {
      if (pinned.error().code == qcore::errors::kNotFound) {
        return qcore::result<verified_worker_launch>::err(supervisor_error(
            qcore::errors::kNotFound,
            "worker executable is missing or unreadable"));
      }
      return qcore::result<verified_worker_launch>::err(pinned.error());
    }
    qcore::security::unique_file_handle pinned_handle =
        std::move(pinned).take_value();
    auto final_path_res =
        qcore::security::final_path_of_handle(pinned_handle);
    if (!final_path_res.has_value()) {
      return qcore::result<verified_worker_launch>::err(
          final_path_res.error());
    }
    const std::filesystem::path verified_path =
        normalize_launch_path(final_path_res.value());

    // The exe bytes feed both the digest pin and the manifest
    // check; read them directly from the pinned handle once.
    const auto exe_bytes = read_handle_bounded(
        pinned_handle, std::uint64_t{256} * 1024U * 1024U,
        "worker executable");
    if (!exe_bytes.has_value()) {
      return qcore::result<verified_worker_launch>::err(exe_bytes.error());
    }
    std::optional<std::array<std::uint8_t, 32>> pin =
        options.worker_digest_pin;
#if defined(QASSIMZ_HAVE_WORKER_DIGEST)
    if (!pin.has_value()) {
      pin = qcore::host::detail::kPinnedWorkerDigest;
    }
#endif
    bool digest_match = false;
    std::optional<qcore::security::sha256_digest> actual_digest;
    if (pin.has_value()) {
      const auto digest = qcore::security::sha256(exe_bytes.value());
      if (!digest.has_value()) {
        return qcore::result<verified_worker_launch>::err(digest.error());
      }
      actual_digest = digest.value();
      digest_match = qcore::security::constant_time_equal(
          digest.value(), pin.value());
    }
    if (digest_match) {
      log(qcore::logging::level::info,
          "worker trusted by content hash pin (SHA-256 match)");
    } else {
      qcore::result<void> authenticode =
          qcore::result<void>::err(supervisor_error(
              qcore::security::errors::kSecurityNotConfigured,
              "worker signer thumbprint is not configured"));
      if (options.authenticode_verifier) {
        authenticode = options.authenticode_verifier(verified_path);
      } else if (options.worker_signer_thumbprint.has_value()) {
        qcore::security::authenticode_verify_options verify_options;
        verify_options.pinned_sha256_thumbprint =
            options.worker_signer_thumbprint.value();
        verify_options.revocation_store = options.revocation_store;
        authenticode = qcore::security::verify_authenticode_file(
            verified_path, verify_options);
      }
      if (!authenticode.has_value()) {
        if (pin.has_value() && actual_digest.has_value()) {
          // Neither trust root vouched for this file: report the
          // integrity failure distinctly, with both digests.
          log(qcore::logging::level::error,
              "worker integrity mismatch: SHA-256 does not match "
              "the pinned digest and no approved signature "
              "vouched for the file",
              {{"expected_sha256",
                hex_encode(pin.value().data(), pin.value().size())},
               {"actual_sha256",
                hex_encode(actual_digest.value().data(),
                           actual_digest.value().size())}});
          return qcore::result<verified_worker_launch>::err(supervisor_error(
              qcore::security::errors::kSecurityWorkerIntegrityMismatch,
              "worker integrity mismatch: expected sha256 " +
                  hex_encode(pin.value().data(), pin.value().size()) +
                  ", actual " +
                  hex_encode(actual_digest.value().data(),
                             actual_digest.value().size())));
        }
        return qcore::result<verified_worker_launch>::err(authenticode.error());
      }
      log(qcore::logging::level::info,
          "worker trusted by Authenticode signature");
    }

    const std::filesystem::path dir = verified_path.parent_path();
    if (const auto bail = stop_bail(); !bail.has_value()) {
      return qcore::result<verified_worker_launch>::err(bail.error());
    }
    // The signed manifest is conditional on the trust source.
    // A digest-pinned build vouches for its own worker bytes, so
    // a build that ships no manifest launches on the pin alone;
    // a manifest that is present is always verified, the
    // Authenticode path always requires one, and an injected
    // verifier always runs. Only the pin-matched, no-verifier,
    // no-manifest case skips the manifest gate.
    std::error_code exists_ec;
    const bool manifest_present =
        std::filesystem::exists(dir / "worker-manifest.json",
                                exists_ec) ||
        std::filesystem::exists(dir / "worker-manifest.sig",
                                exists_ec);
    if (digest_match && !options.manifest_verifier &&
        !manifest_present) {
      log(qcore::logging::level::info,
          "worker trusted by the build-generated digest pin; no "
          "signed manifest shipped, manifest gate skipped");
      return qcore::result<verified_worker_launch>::ok(
          verified_worker_launch{std::move(pinned_handle), verified_path});
    }
    const auto manifest = read_file_bounded(
        dir / "worker-manifest.json", std::uint64_t{64} * 1024U,
        "worker manifest file (worker-manifest.json)");
    if (!manifest.has_value()) {
      return qcore::result<verified_worker_launch>::err(manifest.error());
    }
    const auto signature = read_file_bounded(
        dir / "worker-manifest.sig", std::uint64_t{4} * 1024U,
        "worker manifest signature file (worker-manifest.sig)");
    if (!signature.has_value()) {
      return qcore::result<verified_worker_launch>::err(signature.error());
    }
    if (const auto bail = stop_bail(); !bail.has_value()) {
      return qcore::result<verified_worker_launch>::err(bail.error());
    }

    detail::manifest_verifier_fn verifier = options.manifest_verifier;
    if (!verifier) {
      // Production default: pinned Ed25519 keys + the persistent
      // rollback guard through the launch-semantics adapter.
      // create() guarantees rollback_guard is set on this path.
      // The SHA-256 comparison already ran inside
      // verify_worker_manifest, so apply_fn has nothing left to
      // apply — verify_and_commit still records the version
      // before apply_fn per amendment 5.
      verifier = [this](
                     const qcore::security::signed_payload_request&
                         request) {
        detail::launch_rollback_guard launch_guard(
            *options.rollback_guard);
        return qcore::security::verify_and_commit_pinned_payload(
            request, launch_guard,
            [] { return qcore::result<void>::ok(); });
      };
    }
    const auto manifest_ok = detail::verify_worker_manifest(
        detail::worker_manifest_inputs{manifest.value(),
                                       signature.value(),
                                       exe_bytes.value(),
                                       compiled_codec_pin()},
        verifier);
    if (!manifest_ok.has_value()) {
      return qcore::result<verified_worker_launch>::err(manifest_ok.error());
    }
    return qcore::result<verified_worker_launch>::ok(
        verified_worker_launch{std::move(pinned_handle), verified_path});
#endif
  }

  // ---- one launch: connect -> handshake -> ping -> running -------
  launch_outcome run_one_launch() {
    // Pre-launch binary verification (Phase 06 Step 3): the
    // worker exe must pass Authenticode + signed-manifest checks
    // before any process exists. A failure here is terminal —
    // deterministic for this exe/manifest pair — so it never
    // consumes restart budget. The opt-out (tests with the
    // unsigned test worker) is logged once per cycle, never
    // silent.
    qcore::security::unique_file_handle pinned_exe_handle;
    std::filesystem::path launch_exe_path = worker_exe;
    if (options.require_signed_worker) {
      auto verified = verify_worker_before_launch();
      if (!verified.has_value()) {
        record_error(verified.error());
        return {false, true, std::chrono::milliseconds{0}};
      }
      auto launch_info = std::move(verified).take_value();
      pinned_exe_handle = std::move(launch_info.pinned_handle);
      launch_exe_path = std::move(launch_info.launch_path);
    } else if (!signature_skip_logged) {
      signature_skip_logged = true;
      log(qcore::logging::level::warning,
          "worker signature checks disabled by options "
          "(require_signed_worker=false)");
    }
    // Per-launch pipe name: derived from the host identity seed
    // when one is configured, else the per-cycle random name.
    std::string launch_pipe_name = pipe_name;
    if (!options.pipe_name_seed.empty()) {
      auto seeded = make_seeded_pipe_name(options.pipe_name_seed,
                                          launch_counter);
      if (!seeded.has_value()) {
        record_error(seeded.error());
        return {};
      }
      launch_pipe_name = seeded.value();
    }
    ++launch_counter;

    // Per-launch session token (CNG). The worker receives it via
    // its environment; every other copy is wiped after launch.
    qcore::ipc::cng_token_source cng;
    auto token_made = cng.next_token();
    if (!token_made.has_value()) {
      record_error(token_made.error());
      return {};
    }
    qcore::ipc::session_token token =
        std::move(token_made).take_value();
    std::string token_hex = hex_encode(token.data(), token.size());

    const auto exe_utf8 = detail::path_to_utf8(launch_exe_path);
    if (!exe_utf8.has_value()) {
      qcore::security::secure_zero(token.data(), token.size());
      qcore::security::secure_zero(token_hex.data(), token_hex.size());
      record_error(exe_utf8.error());
      return {};
    }
    // REG-264: the container is decided before anything is spawned. A profile
    // that cannot be resolved, or a directory the container cannot read, stops
    // the launch here rather than producing an unrestricted worker.
    if (options.require_app_container) {
      if (app_container_sid.empty()) {
        auto sid = derive_app_container_sid_text();
        if (!sid.has_value()) {
          qcore::security::secure_zero(token.data(), token.size());
          qcore::security::secure_zero(token_hex.data(), token_hex.size());
          record_error(sid.error());
          return {false, true, std::chrono::milliseconds{0}};
        }
        app_container_sid = sid.value();
      }
      auto granted = grant_container_read(launch_exe_path.parent_path(),
                                                  app_container_sid);
      if (!granted.has_value()) {
        qcore::security::secure_zero(token.data(), token.size());
        qcore::security::secure_zero(token_hex.data(), token_hex.size());
        record_error(granted.error());
        return {false, true, std::chrono::milliseconds{0}};
      }
    } else if (!container_skip_logged) {
      container_skip_logged = true;
      log(qcore::logging::level::warning,
          "worker AppContainer disabled by options "
          "(require_app_container=false)");
    }
    qcore::ipc::child_process_options child_options;
    child_options.exe_path = exe_utf8.value();
    if (!app_container_sid.empty()) {
      child_options.app_container_sid = app_container_sid;
      auto stderr_path = worker_stderr_path();
      if (!stderr_path.has_value()) {
        qcore::security::secure_zero(token.data(), token.size());
        qcore::security::secure_zero(token_hex.data(), token_hex.size());
        record_error(stderr_path.error());
        return {false, true, std::chrono::milliseconds{0}};
      }
      child_options.stderr_path = stderr_path.value();
    }
    std::string child_pipe_arg = launch_pipe_name;
#ifdef QASSIMZ_TESTING
    {
      std::lock_guard<std::mutex> lock(mutex);
      if (!worker_pipe_arg_override.empty()) {
        child_pipe_arg = worker_pipe_arg_override;
      }
    }
#endif
    child_options.arguments_list = {std::move(child_pipe_arg)};
    child_options.env_extra = {
        {"QASSIMZ_IPC_TOKEN", token_hex},
        {"QASSIMZ_IPC_HOST_PID",
         std::to_string(
             static_cast<std::uint32_t>(::GetCurrentProcessId()))}};
    for (const auto& entry : options.extra_env) {
      child_options.env_extra.push_back(entry);
    }
    auto child_made =
        qcore::ipc::child_process::launch(child_options, job.get());
    pinned_exe_handle.reset();
    for (auto& entry : child_options.env_extra) {
      qcore::security::secure_zero(entry.second.data(),
                                   entry.second.size());
    }
    qcore::security::secure_zero(token_hex.data(), token_hex.size());
    if (!child_made.has_value()) {
      qcore::security::secure_zero(token.data(), token.size());
      record_error(ipc_error(
          child_made.error().code,
          "worker launch failed: " + child_made.error().message));
      return {};
    }
    auto child = std::move(child_made).take_value();
    publish_pid(child->pid());
    auto tokens = std::make_shared<fixed_token_source>(token);
    qcore::security::secure_zero(token.data(), token.size());

    // Channel + transport: declared router -> channel -> transport
    // so destruction runs transport, channel, router (the
    // transport drives a non-owning channel*, the channel a
    // non-owning router*).
    qcore::ipc::router router_local(options.logger);
    qcore::ipc::channel_options channel_options;
    channel_options.peer_role = qcore::ipc::role::worker;
    channel_options.timeouts.handshake_timeout =
        options.handshake_timeout;
    // The supervisor is the single restart authority: the
    // channel's internal reconnect is disabled so a disconnect is
    // terminal for this launch and the restart decision (with its
    // backoff and cap) happens exactly once, here.
    channel_options.timeouts.reconnect_max_attempts = 0;
    channel_options.expected_peer_pid = child->pid();
    auto channel_made = qcore::ipc::channel::create(
        channel_options,
        std::make_shared<qcore::ipc::system_clock_source>(), tokens,
        std::make_shared<qcore::ipc::default_authorizer>(),
        &router_local,
        [this](std::uint64_t id,
               qcore::result<qcore::ipc::envelope> outcome) {
          on_response(id, std::move(outcome));
        },
        options.logger);
    if (!channel_made.has_value()) {
      record_error(channel_made.error());
      teardown_launch(nullptr, nullptr, child.get(), false);
      return {};
    }
    auto chan = std::move(channel_made).take_value();

    qcore::ipc::pipe_transport_options transport_options;
    transport_options.pipe_name = launch_pipe_name;
    transport_options.is_server = true;
    transport_options.connect_timeout = kConnectSlice;
    transport_options.pump_timeout = kPumpSlice;
    transport_options.expected_peer_pid = child->pid();
    transport_options.app_container_sid = app_container_sid;
    auto transport_made = qcore::ipc::named_pipe_transport::create(
        transport_options, chan.get(), options.logger);
    if (!transport_made.has_value()) {
      record_error(transport_made.error());
      teardown_launch(chan.get(), nullptr, child.get(), false);
      return {};
    }
    auto transport = std::move(transport_made).take_value();

    // -- connect phase (sliced so a dead worker or a stop request
    //    is seen within one slice, not after the full timeout) --
    const auto launch_started = std::chrono::steady_clock::now();
    const auto connect_deadline =
        launch_started + options.handshake_timeout;
    while (true) {
      if (stop_seen()) {
        teardown_launch(chan.get(), transport.get(), child.get(),
                        false);
        return {true, false, std::chrono::milliseconds{0}};
      }
      if (!child->is_running()) {
        record_error(worker_exit_error(*child, "during connect"));
        teardown_launch(chan.get(), transport.get(), child.get(),
                        false);
        return {};
      }
      fail_queued_calls();
      const auto connected = transport->connect();
      if (connected.has_value()) {
        break;
      }
      if (connected.error().code !=
          qcore::ipc::errors::kIpcTimeout) {
        record_error(ipc_error(
            connected.error().code,
            "worker connect failed: " + connected.error().message));
        teardown_launch(chan.get(), transport.get(), child.get(),
                        false);
        return {};
      }
      transport->disconnect();
      if (std::chrono::steady_clock::now() >= connect_deadline) {
        record_error(ipc_error(
            qcore::ipc::errors::kIpcTimeout,
            "worker connect timeout: worker did not connect in time"));
        teardown_launch(chan.get(), transport.get(), child.get(),
                        false);
        return {};
      }
    }
    const auto connected_at = std::chrono::steady_clock::now();

    // -- handshake phase --
    const auto shaken = chan->begin_handshake();
    if (!shaken.has_value()) {
      record_error(ipc_error(
          shaken.error().code,
          "worker handshake failed: " + shaken.error().message));
      teardown_launch(chan.get(), transport.get(), child.get(),
                      false);
      return {};
    }
    const auto handshake_deadline =
        connected_at + options.handshake_timeout +
        std::chrono::milliseconds{1000};
    while (chan->state() != qcore::ipc::channel_state::connected) {
      if (stop_seen()) {
        teardown_launch(chan.get(), transport.get(), child.get(),
                        false);
        return {true, false, std::chrono::milliseconds{0}};
      }
      fail_queued_calls();
      const auto pumped = transport->pump();
      if (chan->state() == qcore::ipc::channel_state::connected) {
        break;
      }
      // D-44: check handshake timeout BEFORE child->is_running() so a
      // worker that exits immediately after the pipe closes on deadline
      // is reported as a handshake timeout rather than an exit.
      const auto now = std::chrono::steady_clock::now();
      const bool deadline_hit =
          now - connected_at >= options.handshake_timeout;
      if ((!pumped.has_value() &&
           pumped.error().code == qcore::ipc::errors::kIpcNotConnected &&
           chan->state() == qcore::ipc::channel_state::closed &&
           deadline_hit) ||
          now >= handshake_deadline) {
        record_error(ipc_error(qcore::ipc::errors::kIpcTimeout,
                               "worker handshake timeout"));
        teardown_launch(chan.get(), transport.get(), child.get(),
                        false);
        return {};
      }
      if (!child->is_running()) {
        record_error(worker_exit_error(*child, "during handshake"));
        teardown_launch(chan.get(), transport.get(), child.get(),
                        false);
        return {};
      }
      if (!pumped.has_value()) {
        record_error(pumped.error());
        teardown_launch(chan.get(), transport.get(), child.get(),
                        false);
        return {};
      }
      if (chan->state() == qcore::ipc::channel_state::closed) {
        record_error(ipc_error(qcore::ipc::errors::kIpcNotConnected,
                               "channel closed during handshake"));
        teardown_launch(chan.get(), transport.get(), child.get(),
                        false);
        return {};
      }
    }

    // -- liveness proof: worker.ping must echo its payload --
    ping_done = false;
    ping_error.reset();
    ping_reply.clear();
    const std::vector<std::uint8_t> ping_payload{'p', 'i', 'n', 'g'};
    auto ping_sent = chan->send_request("worker.ping", ping_payload);
    if (!ping_sent.has_value()) {
      record_error(ping_sent.error());
      teardown_launch(chan.get(), transport.get(), child.get(),
                      false);
      return {};
    }
    pending[ping_sent.value()] =
        pending_call{pending_call::kind::ping, call_callback{}};
    const auto ping_deadline = std::chrono::steady_clock::now() +
                               std::chrono::milliseconds{6000};
    while (!ping_done) {
      if (stop_seen()) {
        stop_sequence(*chan, *transport, *child);
        return {true, false, std::chrono::milliseconds{0}};
      }
      fail_queued_calls();
      const auto pumped = transport->pump();
      if (ping_done) {
        break;
      }
      if (!child->is_running()) {
        record_error(worker_exit_error(*child, "during ping"));
        teardown_launch(chan.get(), transport.get(), child.get(),
                        false);
        return {};
      }
      if (!pumped.has_value()) {
        record_error(pumped.error());
        teardown_launch(chan.get(), transport.get(), child.get(),
                        false);
        return {};
      }
      if (std::chrono::steady_clock::now() >= ping_deadline) {
        record_error(ipc_error(qcore::ipc::errors::kIpcTimeout,
                               "worker.ping timed out"));
        teardown_launch(chan.get(), transport.get(), child.get(),
                        false);
        return {};
      }
    }
    if (ping_error.has_value()) {
      record_error(ping_error.value());
      teardown_launch(chan.get(), transport.get(), child.get(),
                      false);
      return {};
    }
    if (ping_reply != ping_payload) {
      record_error(ipc_error(
          qcore::ipc::errors::kIpcBadEnvelope,
          "worker.ping reply did not echo the request payload"));
      teardown_launch(chan.get(), transport.get(), child.get(),
                      false);
      return {};
    }

    // -- running --
    publish_state(worker_state::running);
    log(qcore::logging::level::info, "worker running",
        {{"pid", std::to_string(child->pid())},
         {"restarts", std::to_string(restart_count)}});
    const auto running_since = std::chrono::steady_clock::now();
    while (true) {
      if (stop_seen()) {
        stop_sequence(*chan, *transport, *child);
        const auto connected_for =
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - running_since);
        return {true, false, connected_for};
      }
      drain_mailbox_send(*chan, *child);
      pending_requests.store(chan->pending_count(),
                             std::memory_order_release);
      const auto pumped = transport->pump();
      const auto connected_for =
          std::chrono::duration_cast<std::chrono::milliseconds>(
              std::chrono::steady_clock::now() - running_since);
      if (!child->is_running()) {
        record_error(worker_exit_error(*child, "while running"));
        teardown_launch(chan.get(), transport.get(), child.get(),
                        false);
        return {false, false, connected_for};
      }
      if (!pumped.has_value()) {
        record_error(pumped.error());
        teardown_launch(chan.get(), transport.get(), child.get(),
                        false);
        return {false, false, connected_for};
      }
      if (chan->state() == qcore::ipc::channel_state::closed) {
        record_error(ipc_error(qcore::ipc::errors::kIpcNotConnected,
                               "channel closed"));
        teardown_launch(chan.get(), transport.get(), child.get(),
                        false);
        return {false, false, connected_for};
      }
    }
  }

  // Backoff wait: wakes on stop or on a queued call (which fails
  // fast instead of waiting out the delay).
  void wait_interruptible(std::chrono::milliseconds delay) {
    const auto deadline = std::chrono::steady_clock::now() + delay;
    std::unique_lock<std::mutex> lock(mutex);
    while (!stop_seen()) {
      const auto remaining = deadline - std::chrono::steady_clock::now();
      if (remaining <= std::chrono::milliseconds{0}) {
        return;
      }
      wake.wait_for(lock, remaining);
      if (!mailbox.empty()) {
        std::deque<call_command> queued;
        queued.swap(mailbox);
        lock.unlock();
        for (call_command& command : queued) {
          safe_invoke(
              command.callback,
              qcore::result<std::vector<std::uint8_t>>::err(ipc_error(
                  qcore::ipc::errors::kIpcNotConnected,
                  "worker is not running")));
        }
        lock.lock();
      }
    }
  }

  void run_supervision() {
    // Active-process limit 1: the worker fills the job by itself,
    // so it cannot spawn children of its own (Phase 06 Step 2,
    // order 2.1). Breakaway is never permitted (job_object), so
    // there is no spawn path out of the job either.
    qcore::ipc::job_object_options job_options;
    job_options.active_process_limit = 1;
    auto job_made = qcore::ipc::job_object::create(job_options);
    if (!job_made.has_value()) {
      record_error(job_made.error());
      publish_state(worker_state::failed);
      return;
    }
    job = std::move(job_made).take_value();
#ifdef QASSIMZ_TESTING
    {
      std::lock_guard<std::mutex> lock(mutex);
      job_handle = job->native_handle();
    }
#endif
    while (!stop_seen()) {
      publish_state(worker_state::starting);
      const launch_outcome outcome = run_one_launch();
      if (stop_seen() || outcome.stop) {
        break;
      }
      if (outcome.terminal) {
        // Pre-launch verification failed: deterministic for this
        // exe/manifest pair. Retrying cannot succeed, so the
        // restart budget is not consumed — failed immediately,
        // with the security error already recorded.
        log(qcore::logging::level::error,
            "worker binary verification failed; worker stays down");
        publish_state(worker_state::failed);
        return;
      }
      failure_count = detail::next_failure_count(
          policy, failure_count, outcome.connected_for);
      if (detail::restart_budget_exhausted(policy, failure_count)) {
        log(qcore::logging::level::error,
            "worker restart budget exhausted; worker stays down",
            {{"restarts", std::to_string(restart_count)}});
        publish_state(worker_state::failed);
        return;
      }
      ++restart_count;
      publish_restart_count();
      publish_state(worker_state::restarting);
      log(qcore::logging::level::warning, "worker restarting",
          {{"restart", std::to_string(restart_count)},
           {"delay_ms",
            std::to_string(detail::restart_delay(policy, failure_count)
                               .count())}});
      wait_interruptible(detail::restart_delay(policy, failure_count));
    }
  }

  void pump_main() {
    pump_thread_id.store(std::this_thread::get_id(),
                         std::memory_order_release);
    try {
      run_supervision();
    } catch (...) {
      record_error(supervisor_error(
          qcore::errors::kInternal,
          "worker supervisor pump thread failed unexpectedly"));
      publish_state(worker_state::failed);
    }
    // D-21: mark closing and take any remaining queued calls under
    // the same mutex acquisition so no concurrent call() can enqueue
    // after this final drain.
    std::deque<call_command> remaining;
    {
      std::lock_guard<std::mutex> lock(mutex);
      closing = true;
      remaining.swap(mailbox);
    }
    const std::string drain_reason =
        stop_seen() ? "worker supervisor is shutting down"
                    : "worker is not running";
    for (call_command& command : remaining) {
      safe_invoke(command.callback,
                  qcore::result<std::vector<std::uint8_t>>::err(ipc_error(
                      qcore::ipc::errors::kIpcNotConnected, drain_reason)));
    }
    if (job != nullptr) {
      job->close();
      job.reset();
#ifdef QASSIMZ_TESTING
      std::lock_guard<std::mutex> lock(mutex);
      job_handle = nullptr;
#endif
    }
    publish_pid(0);
    if (stop_seen()) {
      publish_state(worker_state::stopped);
    }
    {
      std::lock_guard<std::mutex> lock(mutex);
      thread_done = true;
    }
    wake.notify_all();
    // F-15: the pump is no longer alive only now — after every
    // callback drain and state publish above. A start() refused
    // during a detached predecessor's exit may proceed from here.
    pump_alive.store(false, std::memory_order_release);
  }

  worker_supervisor_options options;
  detail::supervision_policy policy;
  std::string pipe_name;
  std::filesystem::path worker_exe;
  // REG-264: the container SID text, derived once per supervisor and reused by
  // every launch.
  std::string app_container_sid;

  std::thread thread;
  // Serializes start()/stop() thread management so concurrent
  // stop() calls cannot both join() the same thread. Never taken
  // on the pump thread (the self-thread check in stop() runs
  // first, against pump_thread_id).
  std::mutex lifecycle_mutex;
  std::atomic<std::thread::id> pump_thread_id{};
  // F-15: true from just before the pump thread is spawned until
  // pump_main actually exits. A stop() that hits its deadline
  // detaches the thread (D-10) — the thread object stops being
  // joinable while the pump is still running, so joinable() alone
  // cannot gate start(). start() refuses while this is set, so a
  // second pump can never run beside a detached predecessor.
  std::atomic<bool> pump_alive{false};
  std::atomic<bool> stop_requested{false};
  // Log lines the sink threw on (see log()): counted so a broken
  // log path is observable state, not a silent swallow.
  std::atomic<std::uint64_t> dropped_log_lines{0};
  // Channel pending-request count, published by the pump thread
  // after each mailbox drain so a test can prove a request is
  // actually in flight before calling stop(). Read through
  // pending_requests_for_test() only.
  std::atomic<std::size_t> pending_requests{0};

  mutable std::mutex mutex;
  std::condition_variable wake;
  std::deque<call_command> mailbox;  // guarded by mutex
  worker_status snapshot;            // guarded by mutex
#ifdef QASSIMZ_TESTING
  std::string worker_pipe_arg_override;  // guarded by mutex (D-44)
  void* job_handle = nullptr;            // guarded by mutex (D-24, test seam)
#endif
  bool started_once = false;         // guarded by mutex
  bool closing = false;              // guarded by mutex
  bool thread_done = false;          // guarded by mutex

  // Pump-thread only:
  std::unique_ptr<qcore::ipc::job_object> job;
  std::uint32_t failure_count = 0;
  std::uint32_t restart_count = 0;
  // Launches attempted this cycle; feeds the seeded pipe-name
  // derivation so each launch gets a distinct pipe name.
  std::uint64_t launch_counter = 0;
  // The require_signed_worker=false opt-out is logged once per
  // cycle (reset in start()).
  bool signature_skip_logged = false;
  // Order 52: the UNSIGNED development-override warning is
  // logged once per supervisor lifetime, not per launch.
  bool unsigned_warning_logged = false;
  // REG-264: the require_app_container=false opt-out, logged once per
  // supervisor lifetime. Kept beside the other log-once flags so the struct
  // does not gain a hole between a string and a bool (clang-tidy
  // performance.Padding).
  bool container_skip_logged = false;
  std::map<std::uint64_t, pending_call> pending;
  bool ping_done = false;
  std::optional<qcore::error> ping_error;
  std::vector<std::uint8_t> ping_reply;
  bool shutdown_done = false;
};

worker_supervisor::worker_supervisor(std::unique_ptr<impl> impl)
    : impl_(std::move(impl)) {}
qcore::result<std::unique_ptr<worker_supervisor>>
worker_supervisor::create(worker_supervisor_options options) {
  if (options.handshake_timeout <= std::chrono::milliseconds{0} ||
      options.restart_base_delay < std::chrono::milliseconds{0} ||
      options.restart_max_delay < std::chrono::milliseconds{0} ||
      options.stability_period < std::chrono::milliseconds{0}) {
    return qcore::result<std::unique_ptr<worker_supervisor>>::err(
        supervisor_error(qcore::errors::kInvalidArgument,
                         "worker supervisor timeouts/delays must be "
                         "positive (delays may be zero)"));
  }
  if (options.require_signed_worker && !options.manifest_verifier &&
      options.rollback_guard == nullptr) {
    return qcore::result<std::unique_ptr<worker_supervisor>>::err(
        supervisor_error(qcore::errors::kInvalidArgument,
                         "require_signed_worker needs a rollback "
                         "guard (or an injected manifest verifier) "
                         "for manifest verification"));
  }
  auto impl = std::make_unique<worker_supervisor::impl>(
      std::move(options));
  return qcore::result<std::unique_ptr<worker_supervisor>>::ok(
      std::unique_ptr<worker_supervisor>(
          new worker_supervisor(std::move(impl))));
}

worker_supervisor::~worker_supervisor() {
  // A destructor must not let an exception escape: stop() and
  // deferred deletion build allocating/throwing values, so contain
  // every path here. A contained failure is counted in
  // dropped_log_lines — the same observable sink the log path uses
  // — never silently swallowed. Callers that need the stop() error
  // call stop() explicitly before destruction (the host does).
  try {
    if (impl_ != nullptr &&
        std::this_thread::get_id() ==
            impl_->pump_thread_id.load(std::memory_order_acquire)) {
      // D-23: self-destruction from a call() callback on the pump
      // thread. Request stop and post impl_ deletion to a cleanup
      // thread that waits for pump_main() to finish, joins the pump
      // thread, and only then releases impl_ — never detaching the
      // pump thread into a freeing impl.
      {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        impl_->closing = true;
        impl_->stop_requested.store(true, std::memory_order_release);
      }
      impl_->wake.notify_all();
      std::shared_ptr<impl> doomed = impl_;
#ifdef QASSIMZ_TESTING
      deferred_deletions_begin();
#endif
      try {
        std::thread([doomed = std::move(doomed)]() mutable {
          try {
            {
              std::lock_guard<std::mutex> lifecycle_lock(
                  doomed->lifecycle_mutex);
              {
                std::unique_lock<std::mutex> lock(doomed->mutex);
                doomed->wake.wait(
                    lock, [&doomed] { return doomed->thread_done; });
              }
              if (doomed->thread.joinable()) {
                doomed->thread.join();
              }
              doomed->pump_thread_id.store(std::thread::id{},
                                           std::memory_order_release);
            }
            // lifecycle_lock is released; drop doomed now so ~impl
            // runs on this cleanup thread after the pump thread joined.
            doomed.reset();
          } catch (...) {
            if (doomed != nullptr) {
              doomed->dropped_log_lines.fetch_add(1,
                                                  std::memory_order_relaxed);
            }
          }
#ifdef QASSIMZ_TESTING
          deferred_deletions_end();
#endif
        }).detach();
        impl_.reset();
      } catch (...) {
#ifdef QASSIMZ_TESTING
        deferred_deletions_end();
#endif
        if (impl_ != nullptr) {
          impl_->dropped_log_lines.fetch_add(1, std::memory_order_relaxed);
        }
      }
      return;
    }
    static_cast<void>(stop());
  } catch (...) {
    if (impl_ != nullptr) {
      impl_->dropped_log_lines.fetch_add(1, std::memory_order_relaxed);
    }
  }
}

qcore::result<void> worker_supervisor::start() {
  impl& im = *impl_;
  // D-23: self-thread check before taking lifecycle_mutex so a
  // start() called from a worker call callback cannot deadlock
  // against a concurrent stop() holding lifecycle_mutex across join().
  if (std::this_thread::get_id() ==
      im.pump_thread_id.load(std::memory_order_acquire)) {
    return qcore::result<void>::err(supervisor_error(
        qcore::errors::kInvalidArgument,
        "start() must not be called from a worker call callback"));
  }
  std::unique_lock<std::mutex> lifecycle_lock(im.lifecycle_mutex);
  // F-15: a detached predecessor (stop() deadline expiry, D-10)
  // may still be running even though its thread object is no
  // longer joinable. Refuse to spawn a second pump beside it.
  if (im.pump_alive.load(std::memory_order_acquire)) {
    return qcore::result<void>::err(supervisor_error(
        qcore::errors::kInvalidArgument,
        "previous worker pump thread is still exiting"));
  }
  if (im.thread.joinable()) {
    bool done = false;
    {
      std::lock_guard<std::mutex> lock(im.mutex);
      done = im.thread_done;
    }
    if (!done) {
      return qcore::result<void>::err(supervisor_error(
          qcore::errors::kInvalidArgument,
          "worker supervisor is already started"));
    }
    im.thread.join();
  }
  if (im.options.worker_exe.empty()) {
    auto derived = derive_worker_exe();
    if (!derived.has_value()) {
      return qcore::result<void>::err(derived.error());
    }
    im.worker_exe = derived.value();
  } else {
    im.worker_exe = im.options.worker_exe;
  }
  auto pipe = make_pipe_name();
  if (!pipe.has_value()) {
    return qcore::result<void>::err(pipe.error());
  }
  im.pipe_name = pipe.value();
  std::deque<impl::call_command> stale;
  {
    std::lock_guard<std::mutex> lock(im.mutex);
    stale.swap(im.mailbox);
    im.snapshot = worker_status{};
    im.snapshot.state = worker_state::starting;
#ifdef QASSIMZ_TESTING
    im.job_handle = nullptr;
#endif
    im.started_once = true;
    im.closing = false;
    im.thread_done = false;
  }
  im.stop_requested.store(false, std::memory_order_release);
  im.failure_count = 0;
  im.restart_count = 0;
  im.launch_counter = 0;
  im.signature_skip_logged = false;
  try {
    // D-10: the thread holds a shared copy of the impl so a
    // stop() deadline expiry can detach it safely.
    const std::shared_ptr<impl> self = impl_;
    im.pump_alive.store(true, std::memory_order_release);
    im.thread = std::thread([self] { self->pump_main(); });
  } catch (const std::system_error&) {
    im.pump_alive.store(false, std::memory_order_release);
    // No pump thread exists: mark the cycle done so call()
    // completes on the calling thread instead of queueing into a
    // mailbox nobody drains, and a later start() can retry.
    {
      std::lock_guard<std::mutex> lock(im.mutex);
      im.closing = true;
      im.thread_done = true;
      im.snapshot.state = worker_state::stopped;
    }
    im.wake.notify_all();
    return qcore::result<void>::err(supervisor_error(
        qcore::errors::kInternal,
        "could not spawn the worker pump thread"));
  }
  im.pump_thread_id.store(im.thread.get_id(),
                          std::memory_order_release);
  // Stale callbacks complete after the new cycle is live and
  // outside lifecycle_mutex: a callback may itself call stop()
  // or call(), and must not deadlock against this start().
  lifecycle_lock.unlock();
  for (impl::call_command& command : stale) {
    im.safe_invoke(command.callback,
                   qcore::result<std::vector<std::uint8_t>>::err(
                       ipc_error(qcore::ipc::errors::kIpcNotConnected,
                                 "worker supervisor restarted")));
  }
  return qcore::result<void>::ok();
}

qcore::result<worker_status> worker_supervisor::wait_first_outcome(
    std::chrono::milliseconds timeout) {
  impl& im = *impl_;
  std::unique_lock<std::mutex> lock(im.mutex);
  if (!im.started_once) {
    return qcore::result<worker_status>::err(supervisor_error(
        qcore::errors::kInvalidArgument,
        "wait_first_outcome called before start()"));
  }
  const bool done = im.wake.wait_for(lock, timeout, [&im] {
    return im.snapshot.state == worker_state::running ||
           im.snapshot.state == worker_state::failed ||
           im.snapshot.state == worker_state::stopped;
  });
  if (!done) {
    return qcore::result<worker_status>::err(ipc_error(
        qcore::ipc::errors::kIpcTimeout,
        "worker did not reach a first outcome in time"));
  }
  return qcore::result<worker_status>::ok(im.snapshot);
}

void worker_supervisor::call(std::string type,
                             std::vector<std::uint8_t> payload,
                             call_callback callback) {
  impl& im = *impl_;
  bool is_closing = false;
  {
    std::lock_guard<std::mutex> lock(im.mutex);
    is_closing = im.closing;
    // D-21: reject calls once closing so nothing can enqueue after
    // the pump thread's final drain during stop.
    if (im.started_once && !im.thread_done && !im.closing) {
      im.mailbox.push_back(impl::call_command{std::move(type),
                                              std::move(payload),
                                              std::move(callback), std::nullopt});
      im.wake.notify_all();
      return;
    }
  }
  // No pump thread to run the callback on (or supervisor is
  // shutting down): complete the call on the calling thread.
  im.safe_invoke(callback,
                 qcore::result<std::vector<std::uint8_t>>::err(ipc_error(
                     qcore::ipc::errors::kIpcNotConnected,
                     is_closing ? "worker supervisor is shutting down"
                                : "worker supervisor is not running")));
}

void worker_supervisor::call_first_frame(frame_io io, call_callback callback) {
  impl& im = *impl_;
  if (!io.input || !*io.input || !io.output || !*io.output) {
    im.safe_invoke(callback, qcore::result<std::vector<std::uint8_t>>::err(
        ipc_error(qcore::errors::kInvalidArgument, "invalid first-frame handles")));
    return;
  }
  {
    std::lock_guard<std::mutex> lock(im.mutex);
    if (im.started_once && !im.thread_done && !im.closing &&
        im.snapshot.state == worker_state::running) {
      im.mailbox.push_back(impl::call_command{
          std::string(qcore::ipc::kFirstFrameRequestType), {},
          std::move(callback), std::move(io)});
      im.wake.notify_all();
      return;
    }
  }
  im.safe_invoke(callback, qcore::result<std::vector<std::uint8_t>>::err(ipc_error(
      qcore::ipc::errors::kIpcNotConnected, "worker is not ready for a frame request")));
}

qcore::result<void> worker_supervisor::stop() {
  impl& im = *impl_;
  // D-10 / D-21: stop_requested and closing are stored under the
  // same mutex wait_interruptible and call() hold, so neither the
  // backoff wait can lose its wake-up nor call() can enqueue after
  // shutdown begins.
  const auto request_stop = [&im] {
    {
      std::lock_guard<std::mutex> lock(im.mutex);
      im.closing = true;
      im.stop_requested.store(true, std::memory_order_release);
    }
    im.wake.notify_all();
  };
  // Self-thread check first, against the atomic id: taking
  // lifecycle_mutex here could deadlock against a concurrent
  // stop() that holds it across join().
  if (std::this_thread::get_id() ==
      im.pump_thread_id.load(std::memory_order_acquire)) {
    request_stop();
    return qcore::result<void>::err(supervisor_error(
        qcore::errors::kInvalidArgument,
        "stop() must not be called from a worker call callback"));
  }
  std::lock_guard<std::mutex> lifecycle_lock(im.lifecycle_mutex);
  if (!im.thread.joinable()) {
    return qcore::result<void>::ok();
  }
  request_stop();
  // D-10: bounded join. thread_done is set under mutex at the end
  // of pump_main; wait for it up to kStopDeadline, then join (the
  // thread is finishing, so the join is immediate). On expiry the
  // thread is detached — it holds a shared copy of the impl, so
  // nothing dies under it — and stop() reports kIpcTimeout.
  bool done = false;
  {
    std::unique_lock<std::mutex> lock(im.mutex);
    done = im.wake.wait_for(lock, kStopDeadline,
                            [&im] { return im.thread_done; });
  }
  if (!done) {
    im.thread.detach();
    im.pump_thread_id.store(std::thread::id{},
                            std::memory_order_release);
    return qcore::result<void>::err(supervisor_error(
        qcore::ipc::errors::kIpcTimeout,
        "worker pump thread did not stop within the deadline"));
  }
  im.thread.join();
  im.pump_thread_id.store(std::thread::id{},
                          std::memory_order_release);
  return qcore::result<void>::ok();
}

worker_status worker_supervisor::status() const {
  worker_status current;
  {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    current = impl_->snapshot;
  }
  current.dropped_log_lines =
      impl_->dropped_log_lines.load(std::memory_order_relaxed);
  return current;
}

bool worker_supervisor::allow_unsigned_worker_compiled() noexcept {
#if defined(QASSIMZ_ALLOW_UNSIGNED_WORKER)
  return true;
#else
  return false;
#endif
}

#ifdef QASSIMZ_TESTING
std::size_t worker_supervisor::pending_requests_for_test() const {
  return impl_->pending_requests.load(std::memory_order_acquire);
}

bool worker_supervisor::wait_deferred_deletions_for_test(
    std::chrono::milliseconds timeout) {
  deferred_delete_tracker& tracker = deferred_tracker();
  std::unique_lock<std::mutex> lock(tracker.mutex);
  return tracker.cv.wait_for(lock, timeout,
                             [&tracker] { return tracker.active == 0; });
}

std::uint64_t worker_supervisor::deferred_notify_error_count_for_test() {
  return g_deferred_notify_errors.load(std::memory_order_relaxed);
}

void* worker_supervisor::job_handle_for_test() const {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  return impl_->job_handle;
}

void worker_supervisor::set_worker_pipe_arg_override_for_test(
    std::string pipe_arg) {
  std::lock_guard<std::mutex> lock(impl_->mutex);
  impl_->worker_pipe_arg_override = std::move(pipe_arg);
}
#endif

}  // namespace qcore::host
