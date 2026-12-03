// qcore::storage Win32 I/O backend (Phase 05 PR 3).
//
// CreateFileW(CREATE_NEW) temp in the target directory -> WriteFile loop ->
// FlushFileBuffers -> CloseHandle -> MoveFileExW(REPLACE_EXISTING |
// MOVEFILE_WRITE_THROUGH). ERROR_SHARING_VIOLATION / ERROR_ACCESS_DENIED on
// replace map to kStorageSharingViolation so the portable protocol retries
// with bounded backoff (Windows Defender scan locks).
#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <thread>

#include "io_backend.hpp"
#include "qcore/error.hpp"
#include "qcore/storage/errors.hpp"

namespace qcore::storage::detail {
namespace {

qcore::error win32_error(const char* what, DWORD err) {
  int code = errors::kStorageIoFailed;
  if (err == ERROR_DISK_FULL || err == ERROR_HANDLE_DISK_FULL) {
    code = errors::kStorageDiskFull;
  } else if (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION) {
    // Only 32/33 are retryable sharing conflicts. ERROR_ACCESS_DENIED (5)
    // is a real denial (ACL, wrong handle access) and must fail fast —
    // mapping it to sharing would turn programmatic errors into retries.
    code = errors::kStorageSharingViolation;
  } else if (err == ERROR_ACCESS_DENIED) {
    code = errors::kStorageAccessDenied;
  }
  return qcore::error{code,
                      std::string(what) + " failed (Win32 error " +
                          std::to_string(err) + ")",
                      "storage.io_win32"};
}

HANDLE handle_of(const qcore::security::unique_file_handle& handle) {
  return static_cast<HANDLE>(handle.native_handle());
}

class win32_backend final : public io_backend {
 public:
  qcore::result<qcore::security::unique_file_handle> create_new(
      const std::filesystem::path& path) override {
    const HANDLE file = ::CreateFileW(
        path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          win32_error("CreateFileW temp", ::GetLastError()));
    }
    return qcore::result<qcore::security::unique_file_handle>::ok(
        qcore::security::unique_file_handle(file));
  }

  qcore::result<qcore::security::unique_file_handle> open_append(
      const std::filesystem::path& path) override {
    // FILE_SHARE_WRITE is required: a second instance must be able to open
    // the lock file so LockFileEx (not the open) reports the contention.
    const HANDLE file = ::CreateFileW(
        path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          win32_error("CreateFileW append", ::GetLastError()));
    }
    return qcore::result<qcore::security::unique_file_handle>::ok(
        qcore::security::unique_file_handle(file));
  }

  qcore::result<qcore::security::unique_file_handle> open_read_write(
      const std::filesystem::path& path) override {
    const HANDLE file = ::CreateFileW(
        path.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          win32_error("CreateFileW lock file", ::GetLastError()));
    }
    return qcore::result<qcore::security::unique_file_handle>::ok(
        qcore::security::unique_file_handle(file));
  }

  qcore::result<void> try_lock(
      const qcore::security::unique_file_handle& handle) override {
    OVERLAPPED overlapped{};
    if (::LockFileEx(handle_of(handle),
                     LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0,
                     MAXDWORD, MAXDWORD, &overlapped) == FALSE) {
      const DWORD err = ::GetLastError();
      if (err == ERROR_LOCK_VIOLATION) {
        return qcore::result<void>::err(qcore::error{
            errors::kStorageAlreadyRunning,
            "another instance holds the lock", "storage.io_win32"});
      }
      // Lock-context access denial is a real failure, not a Defender
      // sharing retry — report it as I/O failure, not sharing violation.
      return qcore::result<void>::err(qcore::error{
          errors::kStorageIoFailed,
          "LockFileEx failed (Win32 error " + std::to_string(err) + ")",
          "storage.io_win32"});
    }
    return qcore::result<void>::ok();
  }

  qcore::result<void> unlock(
      const qcore::security::unique_file_handle& handle) override {
    OVERLAPPED overlapped{};
    if (::UnlockFileEx(handle_of(handle), 0, MAXDWORD, MAXDWORD,
                       &overlapped) == FALSE) {
      return qcore::result<void>::err(
          win32_error("UnlockFileEx", ::GetLastError()));
    }
    return qcore::result<void>::ok();
  }

  qcore::result<void> truncate(
      const qcore::security::unique_file_handle& handle,
      std::uint64_t size) override {
    LARGE_INTEGER distance{};
    distance.QuadPart = static_cast<LONGLONG>(size);
    if (::SetFilePointerEx(handle_of(handle), distance, nullptr,
                           FILE_BEGIN) == FALSE ||
        ::SetEndOfFile(handle_of(handle)) == FALSE) {
      return qcore::result<void>::err(
          win32_error("SetEndOfFile", ::GetLastError()));
    }
    return qcore::result<void>::ok();
  }

  qcore::result<void> write_all(
      const qcore::security::unique_file_handle& handle,
      std::span<const std::uint8_t> data) override {
    std::size_t done = 0;
    while (done < data.size()) {
      const std::size_t remaining = data.size() - done;
      const DWORD chunk = static_cast<DWORD>(
          remaining > 0x40000000U ? 0x40000000U : remaining);
      DWORD written = 0;
      if (::WriteFile(handle_of(handle), data.data() + done, chunk, &written,
                      nullptr) == FALSE) {
        return qcore::result<void>::err(
            win32_error("WriteFile temp", ::GetLastError()));
      }
      done += written;
    }
    return qcore::result<void>::ok();
  }

  qcore::result<void> flush(
      const qcore::security::unique_file_handle& handle) override {
    if (::FlushFileBuffers(handle_of(handle)) == FALSE) {
      return qcore::result<void>::err(
          win32_error("FlushFileBuffers temp", ::GetLastError()));
    }
    return qcore::result<void>::ok();
  }

  qcore::result<void> close(
      qcore::security::unique_file_handle& handle) override {
    if (!handle) {
      return qcore::result<void>::ok();
    }
    const HANDLE raw = handle_of(handle);
    (void)handle.release();
    if (::CloseHandle(raw) == FALSE) {
      return qcore::result<void>::err(
          win32_error("CloseHandle temp", ::GetLastError()));
    }
    return qcore::result<void>::ok();
  }

  qcore::result<void> replace(const std::filesystem::path& temp,
                              const std::filesystem::path& target) override {
    if (::MoveFileExW(temp.c_str(), target.c_str(),
                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ==
        FALSE) {
      const DWORD err = ::GetLastError();
      // Per-operation mapping: on replace, ERROR_ACCESS_DENIED is how
      // Defender/AV holds surface (MoveFileExW returns 5, not 32, when
      // the target is held open without FILE_SHARE_DELETE), so 5 is
      // retryable HERE only. Open/lock paths keep 5 -> kStorageAccessDenied
      // (fail fast). The message preserves the original Win32 code so a
      // genuine ACL failure stays visible after retries exhaust.
      if (err == ERROR_ACCESS_DENIED) {
        return qcore::result<void>::err(qcore::error{
            errors::kStorageSharingViolation,
            "MoveFileExW replace failed (Win32 error 5)", "storage.io_win32"});
      }
      return qcore::result<void>::err(
          win32_error("MoveFileExW replace", err));
    }
    return qcore::result<void>::ok();
  }

  qcore::result<void> remove(const std::filesystem::path& path) override {
    if (::DeleteFileW(path.c_str()) == FALSE) {
      const DWORD err = ::GetLastError();
      if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) {
        return qcore::result<void>::err(win32_error("DeleteFileW", err));
      }
    }
    return qcore::result<void>::ok();
  }

  qcore::result<std::vector<std::filesystem::path>> list_files(
      const std::filesystem::path& directory) override {
    std::vector<std::filesystem::path> out;
    std::error_code ec;
    if (!std::filesystem::is_directory(directory, ec)) {
      return qcore::result<std::vector<std::filesystem::path>>::ok(
          std::move(out));
    }
    for (const auto& entry :
         std::filesystem::directory_iterator(directory, ec)) {
      if (entry.is_regular_file(ec)) {
        out.push_back(entry.path());
      }
    }
    return qcore::result<std::vector<std::filesystem::path>>::ok(
        std::move(out));
  }

  std::uint32_t process_id() override {
    return static_cast<std::uint32_t>(::GetCurrentProcessId());
  }

  void sleep_ms(int ms) override {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
  }
};

}  // namespace

io_backend& default_io_backend() {
  static win32_backend backend;
  return backend;
}

}  // namespace qcore::storage::detail

#endif  // _WIN32
