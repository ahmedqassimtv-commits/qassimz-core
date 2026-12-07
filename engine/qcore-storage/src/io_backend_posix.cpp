// qcore::storage POSIX I/O backend (Phase 05 PR 3) — used by Linux test
// builds; the shipped Windows build uses io_backend_win32.cpp.
#if !defined(_WIN32)

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <array>
#include <bit>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <system_error>
#include <thread>

#include "io_backend.hpp"
#include "qcore/error.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/storage/errors.hpp"

namespace qcore::storage::detail {
namespace {

constexpr const char* kCategory = "storage.io_posix";

qcore::error posix_error(const char* what, int err) {
  int code = errors::kStorageIoFailed;
  if (err == ENOSPC || err == EDQUOT) {
    code = errors::kStorageDiskFull;
  } else if (err == EACCES || err == EPERM) {
    code = errors::kStorageAccessDenied;
  }
  return qcore::error{code,
                      std::string(what) + ": " + std::strerror(err),
                      kCategory};
}

qcore::error open_error(const char* what, int err) {
  if (err == ELOOP) {
    return qcore::error{
        qcore::security::errors::kSecurityReparsePointRejected,
        std::string(what) + ": symlink or reparse point rejected", kCategory};
  }
  return posix_error(what, err);
}

// File descriptors are stored offset by +1 so fd 0 never reads as the
// handle's empty (nullptr) state.
int fd_of(const qcore::security::unique_file_handle& handle) {
  return static_cast<int>(
             std::bit_cast<std::uintptr_t>(handle.native_handle())) -
         1;
}

void* encode_fd(int fd) {
  return std::bit_cast<void*>(static_cast<std::uintptr_t>(fd) + 1U);
}

class posix_backend final : public io_backend {
 public:
  qcore::result<qcore::security::unique_file_handle> create_new(
      const std::filesystem::path& path) override {
    const int fd = ::open(
        path.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC,
        0600);
    if (fd < 0) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          open_error("open temp file", errno));
    }
    return qcore::result<qcore::security::unique_file_handle>::ok(
        qcore::security::unique_file_handle(encode_fd(fd)));
  }

  qcore::result<qcore::security::unique_file_handle> open_append(
      const std::filesystem::path& path) override {
    const int fd = ::open(
        path.c_str(), O_CREAT | O_APPEND | O_WRONLY | O_NOFOLLOW | O_CLOEXEC,
        0600);
    if (fd < 0) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          open_error("open append file", errno));
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0) {
      const int err = errno;
      (void)::close(fd);
      return qcore::result<qcore::security::unique_file_handle>::err(
          posix_error("fstat append file", err));
    }
    if (!S_ISREG(st.st_mode)) {
      (void)::close(fd);
      return qcore::result<qcore::security::unique_file_handle>::err(
          qcore::error{qcore::errors::kInvalidArgument,
                       "append target is not a regular file", kCategory});
    }
    return qcore::result<qcore::security::unique_file_handle>::ok(
        qcore::security::unique_file_handle(encode_fd(fd)));
  }

  qcore::result<qcore::security::unique_file_handle> open_read_write(
      const std::filesystem::path& path) override {
    const int fd =
        ::open(path.c_str(), O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          open_error("open read/write file", errno));
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0) {
      const int err = errno;
      (void)::close(fd);
      return qcore::result<qcore::security::unique_file_handle>::err(
          posix_error("fstat read/write file", err));
    }
    if (!S_ISREG(st.st_mode)) {
      (void)::close(fd);
      return qcore::result<qcore::security::unique_file_handle>::err(
          qcore::error{qcore::errors::kInvalidArgument,
                       "read/write target is not a regular file", kCategory});
    }
    return qcore::result<qcore::security::unique_file_handle>::ok(
        qcore::security::unique_file_handle(encode_fd(fd)));
  }

  qcore::result<qcore::security::unique_file_handle> open_lock_file(
      const std::filesystem::path& path) override {
    const int fd =
        ::open(path.c_str(), O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          open_error("open lock file", errno));
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0) {
      const int err = errno;
      (void)::close(fd);
      return qcore::result<qcore::security::unique_file_handle>::err(
          posix_error("fstat lock file", err));
    }
    if (!S_ISREG(st.st_mode)) {
      (void)::close(fd);
      return qcore::result<qcore::security::unique_file_handle>::err(
          qcore::error{qcore::errors::kInvalidArgument,
                       "lock file is not a regular file", kCategory});
    }
    return qcore::result<qcore::security::unique_file_handle>::ok(
        qcore::security::unique_file_handle(encode_fd(fd)));
  }

  qcore::result<void> try_lock(
      const qcore::security::unique_file_handle& handle) override {
    if (::flock(fd_of(handle), LOCK_EX | LOCK_NB) != 0) {
      if (errno == EWOULDBLOCK) {
        return qcore::result<void>::err(qcore::error{
            errors::kStorageAlreadyRunning,
            "another instance holds the lock", kCategory});
      }
      return qcore::result<void>::err(posix_error("flock", errno));
    }
    return qcore::result<void>::ok();
  }

  qcore::result<void> unlock(
      const qcore::security::unique_file_handle& handle) override {
    if (::flock(fd_of(handle), LOCK_UN) != 0) {
      return qcore::result<void>::err(posix_error("flock unlock", errno));
    }
    return qcore::result<void>::ok();
  }

  qcore::result<void> truncate(
      const qcore::security::unique_file_handle& handle,
      std::uint64_t size) override {
    if (::ftruncate(fd_of(handle), static_cast<off_t>(size)) != 0) {
      return qcore::result<void>::err(posix_error("ftruncate", errno));
    }
    return qcore::result<void>::ok();
  }

  qcore::result<void> write_all(
      const qcore::security::unique_file_handle& handle,
      std::span<const std::uint8_t> data) override {
    const int fd = fd_of(handle);
    return write_all_loop(
        data, kCategory,
        [fd](std::span<const std::uint8_t> remaining)
            -> qcore::result<std::size_t> {
          while (true) {
            const ssize_t n = ::write(fd, remaining.data(), remaining.size());
            if (n < 0) {
              if (errno == EINTR) {
                continue;
              }
              return qcore::result<std::size_t>::err(
                  posix_error("write temp file", errno));
            }
            return qcore::result<std::size_t>::ok(static_cast<std::size_t>(n));
          }
        });
  }

  qcore::result<void> flush(
      const qcore::security::unique_file_handle& handle) override {
    if (::fsync(fd_of(handle)) != 0) {
      return qcore::result<void>::err(posix_error("fsync temp file", errno));
    }
    return qcore::result<void>::ok();
  }

  qcore::result<void> close(
      qcore::security::unique_file_handle& handle) override {
    if (!handle) {
      return qcore::result<void>::ok();
    }
    const int fd = fd_of(handle);
    (void)handle.release();
    if (::close(fd) != 0) {
      return qcore::result<void>::err(posix_error("close temp file", errno));
    }
    return qcore::result<void>::ok();
  }

  qcore::result<void> replace(const std::filesystem::path& temp,
                              const std::filesystem::path& target) override {
    if (::rename(temp.c_str(), target.c_str()) != 0) {
      return qcore::result<void>::err(posix_error("rename temp file", errno));
    }
    // Durability of the rename itself: fsync the parent directory.
    const std::filesystem::path parent = target.parent_path();
    const int dir_fd =
        ::open(parent.empty() ? "." : parent.c_str(),
               O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dir_fd >= 0) {
      (void)::fsync(dir_fd);
      (void)::close(dir_fd);
    }
    return qcore::result<void>::ok();
  }

  qcore::result<void> remove(const std::filesystem::path& path) override {
    if (::unlink(path.c_str()) != 0 && errno != ENOENT) {
      return qcore::result<void>::err(posix_error("unlink file", errno));
    }
    return qcore::result<void>::ok();
  }

  qcore::result<bool> exists(const std::filesystem::path& path) override {
    std::error_code ec;
    const bool present = std::filesystem::exists(path, ec);
    if (ec) {
      return qcore::result<bool>::err(posix_error("stat file", ec.value()));
    }
    return qcore::result<bool>::ok(present);
  }

  qcore::result<std::vector<std::uint8_t>> read_all(
      const std::filesystem::path& path) override {
    constexpr std::size_t kMaxReadAllBytes =
        std::size_t{64} * std::size_t{1024} * std::size_t{1024};
    const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) {
      return qcore::result<std::vector<std::uint8_t>>::err(
          open_error("open file for read", errno));
    }
    struct stat st {};
    if (::fstat(fd, &st) != 0) {
      const int stat_errno = errno;
      ::close(fd);
      return qcore::result<std::vector<std::uint8_t>>::err(
          posix_error("fstat file for read", stat_errno));
    }
    if (!S_ISREG(st.st_mode)) {
      ::close(fd);
      return qcore::result<std::vector<std::uint8_t>>::err(
          qcore::error{qcore::errors::kInvalidArgument,
                       "read target is not a regular file", kCategory});
    }
    if (st.st_size < 0 ||
        static_cast<std::uint64_t>(st.st_size) > kMaxReadAllBytes) {
      ::close(fd);
      return qcore::result<std::vector<std::uint8_t>>::err(
          qcore::error{errors::kStorageIoFailed,
                       "file exceeds maximum read_all size", kCategory});
    }
    std::vector<std::uint8_t> out;
    std::array<std::uint8_t, std::size_t{64} * 1024> chunk{};
    for (;;) {
      const ssize_t got = ::read(fd, chunk.data(), chunk.size());
      if (got < 0) {
        if (errno == EINTR) {
          continue;
        }
        const int read_errno = errno;
        ::close(fd);
        return qcore::result<std::vector<std::uint8_t>>::err(
            posix_error("read file", read_errno));
      }
      if (got == 0) {
        break;
      }
      const auto got_bytes = static_cast<std::size_t>(got);
      if (got_bytes > kMaxReadAllBytes - out.size()) {
        ::close(fd);
        return qcore::result<std::vector<std::uint8_t>>::err(
            qcore::error{errors::kStorageIoFailed,
                         "file exceeds maximum read_all size", kCategory});
      }
      out.insert(out.end(), chunk.begin(), chunk.begin() + got);
    }
    ::close(fd);
    return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
  }

  qcore::result<std::vector<std::filesystem::path>> list_files(
      const std::filesystem::path& directory) override {
    std::vector<std::filesystem::path> out;
    std::error_code ec;
    const auto status = std::filesystem::status(directory, ec);
    if (ec) {
      if (ec == std::errc::no_such_file_or_directory) {
        return qcore::result<std::vector<std::filesystem::path>>::ok(
            std::move(out));
      }
      return qcore::result<std::vector<std::filesystem::path>>::err(
          qcore::error{errors::kStorageIoFailed,
                       "list_files stat failed: " + ec.message(), kCategory});
    }
    if (!std::filesystem::exists(status)) {
      return qcore::result<std::vector<std::filesystem::path>>::ok(
          std::move(out));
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
    return static_cast<std::uint32_t>(::getpid());
  }

  void sleep_ms(int ms) override {
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
  }
};

}  // namespace

io_backend& default_io_backend() {
  static posix_backend backend;
  return backend;
}

}  // namespace qcore::storage::detail

#endif  // !_WIN32
