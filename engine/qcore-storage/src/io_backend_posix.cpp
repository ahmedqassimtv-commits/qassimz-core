// qcore::storage POSIX I/O backend (Phase 05 PR 3) — used by Linux test
// builds; the shipped Windows build uses io_backend_win32.cpp.
#if !defined(_WIN32)

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <bit>
#include <cerrno>
#include <cstring>
#include <thread>

#include "io_backend.hpp"
#include "qcore/error.hpp"
#include "qcore/storage/errors.hpp"

namespace qcore::storage::detail {
namespace {

qcore::error posix_error(const char* what, int err) {
  const int code = (err == ENOSPC || err == EDQUOT)
                       ? errors::kStorageDiskFull
                       : errors::kStorageIoFailed;
  return qcore::error{code,
                      std::string(what) + ": " + std::strerror(err),
                      "storage.io_posix"};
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
    const int fd = ::open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (fd < 0) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          posix_error("open temp file", errno));
    }
    return qcore::result<qcore::security::unique_file_handle>::ok(
        qcore::security::unique_file_handle(encode_fd(fd)));
  }

  qcore::result<qcore::security::unique_file_handle> open_append(
      const std::filesystem::path& path) override {
    const int fd = ::open(path.c_str(), O_CREAT | O_APPEND | O_WRONLY, 0600);
    if (fd < 0) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          posix_error("open append file", errno));
    }
    return qcore::result<qcore::security::unique_file_handle>::ok(
        qcore::security::unique_file_handle(encode_fd(fd)));
  }

  qcore::result<qcore::security::unique_file_handle> open_read_write(
      const std::filesystem::path& path) override {
    const int fd = ::open(path.c_str(), O_CREAT | O_RDWR, 0600);
    if (fd < 0) {
      return qcore::result<qcore::security::unique_file_handle>::err(
          posix_error("open lock file", errno));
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
            "another instance holds the lock", "storage.io_posix"});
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
    std::size_t done = 0;
    while (done < data.size()) {
      const ssize_t n =
          ::write(fd, data.data() + done, data.size() - done);
      if (n < 0) {
        if (errno == EINTR) {
          continue;
        }
        return qcore::result<void>::err(posix_error("write temp file", errno));
      }
      done += static_cast<std::size_t>(n);
    }
    return qcore::result<void>::ok();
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
    const int dir_fd = ::open(parent.empty() ? "." : parent.c_str(), O_RDONLY);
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
