// qcore::storage Win32 I/O backend (Phase 05 PR 3).
//
// CreateFileW(CREATE_NEW) temp in the target directory -> WriteFile loop ->
// FlushFileBuffers -> CloseHandle -> MoveFileExW(REPLACE_EXISTING |
// MOVEFILE_WRITE_THROUGH). The backend only reports raw outcomes
// (ERROR_SHARING_VIOLATION / ERROR_LOCK_VIOLATION ->
// kStorageSharingViolation, ERROR_ACCESS_DENIED -> kStorageAccessDenied,
// Win32 code preserved in the message); the retry policy lives in
// atomic_file, which owns the budget.
#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <span>
#include <chrono>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "io_backend.hpp"
#include "qcore/error.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/process_hardening.hpp"
#include "qcore/storage/errors.hpp"

namespace qcore::storage::detail {
namespace {

constexpr const char* kCategory = "storage.io_win32";

qcore::error win32_error(const char* what, DWORD err) {
  int code = errors::kStorageIoFailed;
  if (err == ERROR_DISK_FULL || err == ERROR_HANDLE_DISK_FULL) {
    code = errors::kStorageDiskFull;
  } else if (err == ERROR_SHARING_VIOLATION || err == ERROR_LOCK_VIOLATION) {
    // Only 32/33 are retryable sharing conflicts. ERROR_ACCESS_DENIED (5)
    // is reported distinctly so atomic_file can apply its tighter retry cap.
    code = errors::kStorageSharingViolation;
  } else if (err == ERROR_ACCESS_DENIED) {
    code = errors::kStorageAccessDenied;
  }
  return qcore::error{code,
                      std::string(what) + " failed (Win32 error " +
                          std::to_string(err) + ")",
                      kCategory};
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
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          win32_error("CreateFileW temp", ::GetLastError()));
    }
    return qcore::result<qcore::security::unique_file_handle>::ok(
        qcore::security::unique_file_handle(file));
  }

  qcore::result<qcore::security::unique_file_handle> open_append(
      const std::filesystem::path& path) override {
    const HANDLE file = ::CreateFileW(
        path.c_str(), FILE_APPEND_DATA | FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          win32_error("CreateFileW append", ::GetLastError()));
    }
    qcore::security::unique_file_handle handle(file);
    BY_HANDLE_FILE_INFORMATION info{};
    if (::GetFileInformationByHandle(file, &info) == FALSE) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          win32_error("GetFileInformationByHandle append", ::GetLastError()));
    }
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0U) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          qcore::error{qcore::security::errors::kSecurityReparsePointRejected,
                       "append target is a reparse point", kCategory});
    }
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0U) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          qcore::error{qcore::errors::kInvalidArgument,
                       "append target is a directory", kCategory});
    }
    return qcore::result<qcore::security::unique_file_handle>::ok(
        std::move(handle));
  }

  qcore::result<qcore::security::unique_file_handle> open_read_write(
      const std::filesystem::path& path) override {
    const HANDLE file = ::CreateFileW(
        path.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          win32_error("CreateFileW read/write", ::GetLastError()));
    }
    qcore::security::unique_file_handle handle(file);
    BY_HANDLE_FILE_INFORMATION info{};
    if (::GetFileInformationByHandle(file, &info) == FALSE) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          win32_error("GetFileInformationByHandle read/write",
                      ::GetLastError()));
    }
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0U) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          qcore::error{qcore::security::errors::kSecurityReparsePointRejected,
                       "read/write target is a reparse point", kCategory});
    }
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0U) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          qcore::error{qcore::errors::kInvalidArgument,
                       "read/write target is a directory", kCategory});
    }
    return qcore::result<qcore::security::unique_file_handle>::ok(
        std::move(handle));
  }

  qcore::result<qcore::security::unique_file_handle> open_lock_file(
      const std::filesystem::path& path) override {
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(path, ec);
    if (!ec && std::filesystem::is_symlink(status)) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          qcore::error{qcore::security::errors::kSecurityReparsePointRejected,
                       "lock file is a symlink or reparse point", kCategory});
    }
    const HANDLE file = ::CreateFileW(
        path.c_str(), GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          win32_error("CreateFileW lock file", ::GetLastError()));
    }
    qcore::security::unique_file_handle handle(file);
    BY_HANDLE_FILE_INFORMATION info{};
    if (::GetFileInformationByHandle(file, &info) == FALSE) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          win32_error("GetFileInformationByHandle lock file",
                      ::GetLastError()));
    }
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0U) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          qcore::error{qcore::security::errors::kSecurityReparsePointRejected,
                       "lock file is a reparse point", kCategory});
    }
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0U) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          qcore::error{qcore::errors::kInvalidArgument,
                       "lock file path is a directory", kCategory});
    }
    const std::filesystem::path parent = path.parent_path();
    if (!parent.empty()) {
      auto within = qcore::security::is_handle_within_root(parent, handle);
      if (!within.has_value()) {
        return qcore::result<qcore::security::unique_file_handle>::err(
            within.error());
      }
      if (!within.value()) {
        return qcore::result<qcore::security::unique_file_handle>::err(
            qcore::error{qcore::security::errors::kSecurityPathOutsideRoot,
                         "lock file escaped parent directory", kCategory});
      }
    }
    return qcore::result<qcore::security::unique_file_handle>::ok(
        std::move(handle));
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
            "another instance holds the lock", kCategory});
      }
      return qcore::result<void>::err(qcore::error{
          errors::kStorageIoFailed,
          "LockFileEx failed (Win32 error " + std::to_string(err) + ")",
          kCategory});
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
    return write_all_loop(
        data, kCategory,
        [&handle](
            std::span<const std::uint8_t> remaining) -> qcore::result<std::size_t> {
          const DWORD chunk = static_cast<DWORD>(
              remaining.size() > 0x40000000U ? 0x40000000U : remaining.size());
          DWORD written = 0;
          if (::WriteFile(handle_of(handle), remaining.data(), chunk, &written,
                          nullptr) == FALSE) {
            return qcore::result<std::size_t>::err(
                win32_error("WriteFile", ::GetLastError()));
          }
          return qcore::result<std::size_t>::ok(
              static_cast<std::size_t>(written));
        });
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
      return qcore::result<void>::err(
          win32_error("MoveFileExW replace", ::GetLastError()));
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

  qcore::result<bool> exists(const std::filesystem::path& path) override {
    std::error_code ec;
    const bool present = std::filesystem::exists(path, ec);
    if (ec) {
      return qcore::result<bool>::err(
          win32_error("exists stat", static_cast<DWORD>(ec.value())));
    }
    return qcore::result<bool>::ok(present);
  }

  qcore::result<std::vector<std::uint8_t>> read_all(
      const std::filesystem::path& path) override {
    constexpr std::size_t kMaxReadAllBytes =
        std::size_t{64} * std::size_t{1024} * std::size_t{1024};
    const HANDLE file = ::CreateFileW(
        path.c_str(), GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
      return qcore::result<std::vector<std::uint8_t>>::err(
          win32_error("CreateFileW read", ::GetLastError()));
    }
    qcore::security::unique_file_handle handle(file);
    BY_HANDLE_FILE_INFORMATION info{};
    if (::GetFileInformationByHandle(file, &info) == FALSE) {
      return qcore::result<std::vector<std::uint8_t>>::err(
          win32_error("GetFileInformationByHandle read", ::GetLastError()));
    }
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0U) {
      return qcore::result<std::vector<std::uint8_t>>::err(
          qcore::error{qcore::security::errors::kSecurityReparsePointRejected,
                       "read target is a reparse point", kCategory});
    }
    if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0U) {
      return qcore::result<std::vector<std::uint8_t>>::err(
          qcore::error{qcore::errors::kInvalidArgument,
                       "read target is a directory", kCategory});
    }
    LARGE_INTEGER file_size{};
    if (::GetFileSizeEx(file, &file_size) == FALSE) {
      return qcore::result<std::vector<std::uint8_t>>::err(
          win32_error("GetFileSizeEx read", ::GetLastError()));
    }
    if (file_size.QuadPart < 0 ||
        static_cast<std::uint64_t>(file_size.QuadPart) > kMaxReadAllBytes) {
      return qcore::result<std::vector<std::uint8_t>>::err(
          qcore::error{errors::kStorageIoFailed,
                       "file exceeds maximum read_all size", kCategory});
    }
    std::vector<std::uint8_t> out;
    // Heap buffer: a 64 KiB stack array trips MSVC /analyze
    // C6262. The span piece avoids iterator-difference arithmetic
    // (size_t -> ptrdiff_t narrowing) entirely.
    std::vector<std::uint8_t> chunk(std::size_t{64} * 1024);
    for (;;) {
      DWORD got = 0;
      if (::ReadFile(file, chunk.data(),
                     static_cast<DWORD>(chunk.size()), &got,
                     nullptr) == FALSE) {
        return qcore::result<std::vector<std::uint8_t>>::err(
            win32_error("ReadFile", ::GetLastError()));
      }
      if (got == 0) {
        break;
      }
      const auto got_bytes = static_cast<std::size_t>(got);
      if (got_bytes > kMaxReadAllBytes - out.size()) {
        return qcore::result<std::vector<std::uint8_t>>::err(
            qcore::error{errors::kStorageIoFailed,
                         "file exceeds maximum read_all size", kCategory});
      }
      const std::span<const std::uint8_t> piece(chunk.data(), got_bytes);
      out.insert(out.end(), piece.begin(), piece.end());
    }
    return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
  }

  qcore::result<std::vector<std::filesystem::path>> list_files(
      const std::filesystem::path& directory) override {
    std::vector<std::filesystem::path> out;
    const auto missing_directory_result =
        [&]() -> qcore::result<std::vector<std::filesystem::path>> {
      std::filesystem::path ancestor = directory.parent_path();
      while (!ancestor.empty()) {
        std::error_code parent_ec;
        const auto parent_status =
            std::filesystem::status(ancestor, parent_ec);
        if (parent_ec == std::errc::no_such_file_or_directory ||
            parent_ec == std::errc::not_a_directory ||
            (!parent_ec && !std::filesystem::exists(parent_status))) {
          const auto parent = ancestor.parent_path();
          if (parent == ancestor) {
            break;
          }
          ancestor = parent;
          continue;
        }
        if (parent_ec) {
          return qcore::result<std::vector<std::filesystem::path>>::err(
              qcore::error{errors::kStorageIoFailed,
                           "list_files parent stat failed: " +
                               parent_ec.message(),
                           kCategory});
        }
        if (!std::filesystem::is_directory(parent_status)) {
          return qcore::result<std::vector<std::filesystem::path>>::err(
              qcore::error{errors::kStorageIoFailed,
                           "list_files parent is not a directory", kCategory});
        }
        break;
      }
      return qcore::result<std::vector<std::filesystem::path>>::ok(
          std::move(out));
    };
    std::error_code ec;
    const auto status = std::filesystem::status(directory, ec);
    if (ec) {
      if (ec == std::errc::no_such_file_or_directory ||
          ec == std::errc::not_a_directory) {
        return missing_directory_result();
      }
      return qcore::result<std::vector<std::filesystem::path>>::err(
          qcore::error{errors::kStorageIoFailed,
                       "list_files stat failed: " + ec.message(), kCategory});
    }
    if (!std::filesystem::exists(status)) {
      return missing_directory_result();
    }
    if (!std::filesystem::is_directory(status)) {
      return qcore::result<std::vector<std::filesystem::path>>::err(
          qcore::error{errors::kStorageIoFailed,
                       "list_files target is not a directory", kCategory});
    }
    std::filesystem::directory_iterator it(directory, ec);
    if (ec) {
      return qcore::result<std::vector<std::filesystem::path>>::err(
          qcore::error{errors::kStorageIoFailed,
                       "list_files open directory failed: " + ec.message(),
                       kCategory});
    }
    const std::filesystem::directory_iterator end;
    for (; it != end; it.increment(ec)) {
      if (ec) {
        return qcore::result<std::vector<std::filesystem::path>>::err(
            qcore::error{errors::kStorageIoFailed,
                         "list_files iteration failed: " + ec.message(),
                         kCategory});
      }
      std::error_code entry_ec;
      const bool is_reg = it->is_regular_file(entry_ec);
      if (entry_ec) {
        return qcore::result<std::vector<std::filesystem::path>>::err(
            qcore::error{errors::kStorageIoFailed,
                         "list_files entry stat failed: " + entry_ec.message(),
                         kCategory});
      }
      if (is_reg) {
        out.push_back(it->path());
      }
    }
    if (ec) {
      return qcore::result<std::vector<std::filesystem::path>>::err(
          qcore::error{errors::kStorageIoFailed,
                       "list_files iteration failed: " + ec.message(),
                       kCategory});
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
