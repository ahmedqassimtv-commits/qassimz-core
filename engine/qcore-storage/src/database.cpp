// qcore::storage::database implementation (Phase 05 PR 4). All SQLite and
// platform details live here; the public header stays pure C++20.
#include "qcore/storage/database.hpp"

#include <sqlite3.h>

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <cerrno>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <limits>
#include <system_error>
#include <utility>

#include "database_internal.hpp"
#include "io_backend.hpp"
#include "qcore/logging.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/process_hardening.hpp"
#include "qcore/storage/atomic_file.hpp"
#include "qcore/storage/errors.hpp"

namespace qcore::storage {

namespace detail {

qcore::result<int> checked_int_size(std::size_t size, const char* what) {
  if (size > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
    return qcore::result<int>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        std::string(what) + " size exceeds INT_MAX", "storage.database"));
  }
  return qcore::result<int>::ok(static_cast<int>(size));
}

struct database_impl {
  database_impl() = default;
  database_impl(const database_impl&) = delete;
  database_impl& operator=(const database_impl&) = delete;
  database_impl(database_impl&&) = delete;
  database_impl& operator=(database_impl&&) = delete;

  sqlite3* db = nullptr;
  std::filesystem::path path;
  std::uint32_t schema_version = 0;
  bool transaction_active = false;

  ~database_impl() {
    if (db != nullptr) {
      const int rc = sqlite3_close_v2(db);
      if (rc != SQLITE_OK) {
        try {
          qcore::logging::logger::instance().log(
              qcore::logging::level::warning,
              "sqlite3_close_v2 returned " + std::to_string(rc),
              "storage.database");
        } catch (...) {
          (void)0;
        }
      }
      db = nullptr;
    }
  }
};

}  // namespace detail

namespace {

constexpr const char* kCategory = "storage.database";

qcore::error db_error(sqlite3* db, int code, const char* what) {
  std::string message = what;
  if (db != nullptr) {
    message += ": ";
    message += sqlite3_errmsg(db);
  }
  return qcore::make_error(code, message, kCategory);
}

int map_sqlite_code(int rc) {
  if (rc == SQLITE_CORRUPT || rc == SQLITE_NOTADB) {
    return errors::kStorageCorruptionDetected;
  }
  if (rc == SQLITE_FULL) {
    return errors::kStorageDiskFull;
  }
  return errors::kStorageDatabaseError;
}

std::string path_to_utf8(const std::filesystem::path& path) {
  const std::u8string utf8 = path.u8string();
  return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
}

// SQLITE_TRANSIENT is defined as ((sqlite3_destructor_type)-1), an
// int-to-pointer cast that performance-no-int-to-ptr rejects. Materialize
// the same value without a cast.
sqlite3_destructor_type transient_destructor() {
  const std::intptr_t minus_one = -1;
  sqlite3_destructor_type destructor = nullptr;
  static_assert(sizeof(destructor) == sizeof(minus_one));
  std::memcpy(static_cast<void*>(&destructor), &minus_one, sizeof(destructor));
  return destructor;
}

bool tail_is_blank(const char* tail) {
  if (tail == nullptr) {
    return true;
  }
  for (const char* p = tail; *p != '\0'; ++p) {
    if (*p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
      return false;
    }
  }
  return true;
}

qcore::result<sqlite3_stmt*> prepare_one(sqlite3* db, std::string_view sql) {
  auto len = detail::checked_int_size(sql.size(), "SQL");
  if (!len.has_value()) {
    return qcore::result<sqlite3_stmt*>::err(len.error());
  }
  sqlite3_stmt* stmt = nullptr;
  const char* tail = nullptr;
  const std::string sql_copy(sql);
  const int rc =
      sqlite3_prepare_v2(db, sql_copy.c_str(), len.value(), &stmt, &tail);
  if (rc != SQLITE_OK) {
    return qcore::result<sqlite3_stmt*>::err(
        db_error(db, map_sqlite_code(rc), "prepare failed"));
  }
  if (stmt == nullptr) {
    return qcore::result<sqlite3_stmt*>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "SQL contains no statement",
        kCategory));
  }
  if (!tail_is_blank(tail)) {
    sqlite3_finalize(stmt);
    return qcore::result<sqlite3_stmt*>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "SQL contains more than one statement; trailing SQL is rejected",
        kCategory));
  }
  return qcore::result<sqlite3_stmt*>::ok(stmt);
}

qcore::result<void> run_to_done(sqlite3* db, sqlite3_stmt* stmt,
                                const char* what) {
  int rc = sqlite3_step(stmt);
  while (rc == SQLITE_ROW) {
    rc = sqlite3_step(stmt);
  }
  if (rc != SQLITE_DONE) {
    return qcore::result<void>::err(db_error(db, map_sqlite_code(rc), what));
  }
  return qcore::result<void>::ok();
}

qcore::result<void> exec_raw(sqlite3* db, std::string_view sql) {
  auto stmt = prepare_one(db, sql);
  if (!stmt.has_value()) {
    return qcore::result<void>::err(stmt.error());
  }
  auto ran = run_to_done(db, stmt.value(), "exec failed");
  sqlite3_finalize(stmt.value());
  return ran;
}

qcore::result<std::string> query_single_text(sqlite3* db, std::string_view sql,
                                             const char* what) {
  auto stmt = prepare_one(db, sql);
  if (!stmt.has_value()) {
    return qcore::result<std::string>::err(stmt.error());
  }
  sqlite3_stmt* raw = stmt.value();
  const int rc = sqlite3_step(raw);
  if (rc != SQLITE_ROW) {
    sqlite3_finalize(raw);
    return qcore::result<std::string>::err(
        db_error(db, map_sqlite_code(rc), what));
  }
  const unsigned char* text = sqlite3_column_text(raw, 0);
  std::string value =
      text == nullptr ? std::string{}
                      : std::string(reinterpret_cast<const char*>(text));
  sqlite3_finalize(raw);
  return qcore::result<std::string>::ok(value);
}

qcore::result<std::int64_t> query_single_int(sqlite3* db, std::string_view sql,
                                             const char* what) {
  auto stmt = prepare_one(db, sql);
  if (!stmt.has_value()) {
    return qcore::result<std::int64_t>::err(stmt.error());
  }
  sqlite3_stmt* raw = stmt.value();
  const int rc = sqlite3_step(raw);
  if (rc != SQLITE_ROW) {
    sqlite3_finalize(raw);
    return qcore::result<std::int64_t>::err(
        db_error(db, map_sqlite_code(rc), what));
  }
  const std::int64_t value = sqlite3_column_int64(raw, 0);
  sqlite3_finalize(raw);
  return qcore::result<std::int64_t>::ok(value);
}

qcore::result<void> verify_quick_check(sqlite3* db, int failure_code) {
  auto result = query_single_text(db, "PRAGMA quick_check", "quick_check");
  if (!result.has_value()) {
    return qcore::result<void>::err(result.error());
  }
  if (result.value() != "ok") {
    return qcore::result<void>::err(qcore::make_error(
        failure_code, "quick_check reported corruption: " + result.value(),
        kCategory));
  }
  return qcore::result<void>::ok();
}

std::string utc_timestamp_now() {
  const std::time_t now = std::time(nullptr);
  std::tm tm{};
#if defined(_WIN32)
  gmtime_s(&tm, &now);
#else
  gmtime_r(&now, &tm);
#endif
  std::array<char, 32> buffer{};
  const std::size_t written =
      std::strftime(buffer.data(), buffer.size(), "%Y%m%dT%H%M%SZ", &tm);
  return std::string(buffer.data(), written);
}

}  // namespace

struct statement::impl {
  impl() = default;
  impl(const impl&) = delete;
  impl& operator=(const impl&) = delete;
  impl(impl&&) = delete;
  impl& operator=(impl&&) = delete;

  // Declared before stmt so owner outlives stmt during destruction (STO-12).
  std::shared_ptr<detail::database_impl> owner;
  sqlite3_stmt* stmt = nullptr;

  ~impl() {
    if (stmt != nullptr) {
      sqlite3_finalize(stmt);
      stmt = nullptr;
    }
  }
};

database::database(database&& other) noexcept = default;
database& database::operator=(database&& other) noexcept = default;
database::~database() = default;

statement::statement() noexcept = default;
statement::statement(statement&& other) noexcept = default;
statement& statement::operator=(statement&& other) noexcept = default;
statement::~statement() = default;

transaction::transaction(transaction&& other) noexcept
    : owner_(std::move(other.owner_)),
      active_(other.active_),
      rollback_failed_(other.rollback_failed_) {
  other.owner_.reset();
  other.active_ = false;
}

transaction& transaction::operator=(transaction&& other) noexcept {
  if (this != &other) {
    if (active_) {
      rollback_noexcept();
    }
    owner_ = std::move(other.owner_);
    active_ = other.active_;
    rollback_failed_ = rollback_failed_ || other.rollback_failed_;
    other.owner_.reset();
    other.active_ = false;
  }
  return *this;
}

transaction::~transaction() {
  if (active_) {
    rollback_noexcept();
  }
}

// Rollback without allocating: used from noexcept contexts (destructor,
// move assignment). Locks weak_ptr<database_impl> (STO-12) so destroying
// database before transaction never dereferences a dangling pointer.
void transaction::rollback_noexcept() noexcept {
  active_ = false;
  try {
    auto impl = owner_.lock();
    if (!impl || impl->db == nullptr) {
      rollback_failed_ = true;
      return;
    }
    impl->transaction_active = false;
    const int rc =
        sqlite3_exec(impl->db, "ROLLBACK;", nullptr, nullptr, nullptr);
    if (rc != SQLITE_OK) {
      rollback_failed_ = true;
    }
  } catch (...) {
    rollback_failed_ = true;
  }
}

qcore::result<void> transaction::commit() {
  auto impl = owner_.lock();
  if (!active_ || !impl || impl->db == nullptr) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "commit on inactive transaction",
        kCategory));
  }
  auto result = exec_raw(impl->db, "COMMIT");
  if (result.has_value()) {
    active_ = false;
    impl->transaction_active = false;
  }
  return result;
}

qcore::result<void> transaction::rollback() {
  auto impl = owner_.lock();
  if (!active_ || !impl || impl->db == nullptr) {
    active_ = false;
    return qcore::result<void>::ok();
  }
  auto result = exec_raw(impl->db, "ROLLBACK");
  active_ = false;
  impl->transaction_active = false;
  return result;
}

namespace {

struct pinned_db_file {
#if defined(_WIN32)
  qcore::security::unique_file_handle handle;
  std::filesystem::path pinned_final_path;
#else
  int fd = -1;
  dev_t dev = 0;
  ino_t ino = 0;
#endif
  std::filesystem::path parent_dir;

  pinned_db_file() = default;
  ~pinned_db_file() noexcept { reset(); }
  pinned_db_file(const pinned_db_file&) = delete;
  pinned_db_file& operator=(const pinned_db_file&) = delete;
  pinned_db_file(pinned_db_file&& other) noexcept
      :
#if defined(_WIN32)
        handle(std::move(other.handle)),
        pinned_final_path(std::move(other.pinned_final_path)),
#else
        fd(other.fd),
        dev(other.dev),
        ino(other.ino),
#endif
        parent_dir(std::move(other.parent_dir)) {
#if !defined(_WIN32)
    other.fd = -1;
#endif
  }
  pinned_db_file& operator=(pinned_db_file&& other) noexcept {
    if (this != &other) {
      reset();
#if defined(_WIN32)
      handle = std::move(other.handle);
      pinned_final_path = std::move(other.pinned_final_path);
#else
      fd = other.fd;
      dev = other.dev;
      ino = other.ino;
      other.fd = -1;
#endif
      parent_dir = std::move(other.parent_dir);
    }
    return *this;
  }

  void reset() noexcept {
#if defined(_WIN32)
    handle.reset();
    pinned_final_path.clear();
#else
    if (fd >= 0) {
      (void)::close(fd);
      fd = -1;
    }
#endif
  }

  // Re-verifies the exact file SQLite opened before any PRAGMA or query runs:
  // refuses symlinks/reparse points, enforces parent containment, and when a
  // pre-existing file was pinned, confirms SQLite opened the exact same file.
  qcore::result<void> verify_opened_sqlite(sqlite3* db) const {
    const char* raw_name = sqlite3_db_filename(db, "main");
    if (raw_name == nullptr || raw_name[0] == '\0') {
      return qcore::result<void>::err(qcore::make_error(
          errors::kStorageIoFailed, "sqlite opened unnamed database",
          kCategory));
    }
    const std::u8string u8(reinterpret_cast<const char8_t*>(raw_name));
    const std::filesystem::path opened_path(u8);
#if defined(_WIN32)
    qcore::security::open_file_options open_opts;
    open_opts.access = qcore::security::file_access::read;
    open_opts.share = qcore::security::file_share::read_write;
    auto check_handle =
        qcore::security::open_file_no_reparse(opened_path, open_opts);
    if (!check_handle.has_value()) {
      return qcore::result<void>::err(check_handle.error());
    }
    if (!parent_dir.empty()) {
      auto within =
          qcore::security::is_handle_within_root(parent_dir, check_handle.value());
      if (!within.has_value()) {
        return qcore::result<void>::err(within.error());
      }
      if (!within.value()) {
        return qcore::result<void>::err(qcore::make_error(
            qcore::security::errors::kSecurityPathOutsideRoot,
            "opened database escaped parent directory", kCategory));
      }
    }
    if (!pinned_final_path.empty()) {
      auto actual_final =
          qcore::security::final_path_of_handle(check_handle.value());
      if (!actual_final.has_value()) {
        return qcore::result<void>::err(actual_final.error());
      }
      if (actual_final.value() != pinned_final_path) {
        return qcore::result<void>::err(qcore::make_error(
            qcore::security::errors::kSecurityReparsePointRejected,
            "database path changed between verification and open", kCategory));
      }
    }
#else
    const int check_fd =
        ::open(opened_path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (check_fd < 0) {
      if (errno == ELOOP) {
        return qcore::result<void>::err(qcore::make_error(
            qcore::security::errors::kSecurityReparsePointRejected,
            "opened database is a symlink or reparse point", kCategory));
      }
      return qcore::result<void>::err(qcore::make_error(
          errors::kStorageIoFailed,
          std::string("cannot verify opened database: ") + std::strerror(errno),
          kCategory));
    }
    struct stat st {};
    const int rc = ::fstat(check_fd, &st);
    const int err = errno;
    (void)::close(check_fd);
    if (rc != 0) {
      return qcore::result<void>::err(qcore::make_error(
          errors::kStorageIoFailed,
          std::string("cannot fstat opened database: ") + std::strerror(err),
          kCategory));
    }
    if (!S_ISREG(st.st_mode)) {
      return qcore::result<void>::err(qcore::make_error(
          errors::kStorageIoFailed, "opened database is not a regular file",
          kCategory));
    }
    if (fd >= 0 && (st.st_dev != dev || st.st_ino != ino)) {
      return qcore::result<void>::err(qcore::make_error(
          qcore::security::errors::kSecurityReparsePointRejected,
          "database file identity changed between verification and open",
          kCategory));
    }
#endif
    return qcore::result<void>::ok();
  }
};

qcore::result<pinned_db_file> verify_single_file_no_reparse(
    const std::filesystem::path& path, const char* label, bool keep_pinned) {
  pinned_db_file pinned;
  pinned.parent_dir = path.parent_path();
  std::error_code ec;
  const auto status = std::filesystem::symlink_status(path, ec);
  if (ec) {
    if (ec == std::errc::no_such_file_or_directory) {
      return qcore::result<pinned_db_file>::ok(std::move(pinned));
    }
    return qcore::result<pinned_db_file>::err(qcore::make_error(
        errors::kStorageIoFailed,
        std::string("cannot stat ") + label + ": " + ec.message(), kCategory));
  }
  if (!std::filesystem::exists(status)) {
    return qcore::result<pinned_db_file>::ok(std::move(pinned));
  }
  if (std::filesystem::is_symlink(status)) {
    return qcore::result<pinned_db_file>::err(qcore::make_error(
        qcore::security::errors::kSecurityReparsePointRejected,
        std::string(label) + " is a symlink or reparse point", kCategory));
  }
  if (!std::filesystem::is_regular_file(status)) {
    return qcore::result<pinned_db_file>::err(qcore::make_error(
        errors::kStorageIoFailed, std::string(label) + " is not a regular file",
        kCategory));
  }

#if defined(_WIN32)
  qcore::security::open_file_options open_opts;
  open_opts.access = qcore::security::file_access::read;
  open_opts.share = qcore::security::file_share::read_write;
  auto opened = qcore::security::open_file_no_reparse(path, open_opts);
  if (!opened.has_value()) {
    if (opened.error().code ==
            qcore::security::errors::kSecurityReparsePointRejected ||
        opened.error().code ==
            qcore::security::errors::kSecurityPathOutsideRoot) {
      return qcore::result<pinned_db_file>::err(opened.error());
    }
    if (opened.error().code == qcore::errors::kNotFound) {
      return qcore::result<pinned_db_file>::ok(std::move(pinned));
    }
    return qcore::result<pinned_db_file>::err(qcore::make_error(
        errors::kStorageIoFailed,
        std::string("cannot verify ") + label + ": " + opened.error().message,
        kCategory));
  }
  qcore::security::unique_file_handle handle = std::move(opened).take_value();
  if (!pinned.parent_dir.empty()) {
    auto within =
        qcore::security::is_handle_within_root(pinned.parent_dir, handle);
    if (!within.has_value()) {
      return qcore::result<pinned_db_file>::err(within.error());
    }
    if (!within.value()) {
      return qcore::result<pinned_db_file>::err(qcore::make_error(
          qcore::security::errors::kSecurityPathOutsideRoot,
          std::string(label) + " escaped parent directory", kCategory));
    }
  }
  if (keep_pinned) {
    auto final_p = qcore::security::final_path_of_handle(handle);
    if (!final_p.has_value()) {
      return qcore::result<pinned_db_file>::err(final_p.error());
    }
    pinned.pinned_final_path = std::move(final_p).take_value();
    pinned.handle = std::move(handle);
  }
#else
  const int fd = ::open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
  if (fd < 0) {
    if (errno == ELOOP) {
      return qcore::result<pinned_db_file>::err(qcore::make_error(
          qcore::security::errors::kSecurityReparsePointRejected,
          std::string(label) + " is a symlink or reparse point", kCategory));
    }
    if (errno == ENOENT) {
      return qcore::result<pinned_db_file>::ok(std::move(pinned));
    }
    return qcore::result<pinned_db_file>::err(qcore::make_error(
        errors::kStorageIoFailed,
        std::string("cannot open ") + label + " for verification: " +
            std::strerror(errno),
        kCategory));
  }
  struct stat st {};
  const int fstat_rc = ::fstat(fd, &st);
  const int fstat_err = errno;
  if (fstat_rc != 0) {
    (void)::close(fd);
    return qcore::result<pinned_db_file>::err(qcore::make_error(
        errors::kStorageIoFailed,
        std::string("cannot fstat ") + label + ": " + std::strerror(fstat_err),
        kCategory));
  }
  if (!S_ISREG(st.st_mode)) {
    (void)::close(fd);
    return qcore::result<pinned_db_file>::err(qcore::make_error(
        errors::kStorageIoFailed, std::string(label) + " is not a regular file",
        kCategory));
  }
  if (keep_pinned) {
    pinned.fd = fd;
    pinned.dev = st.st_dev;
    pinned.ino = st.st_ino;
  } else {
    (void)::close(fd);
  }
#endif
  return qcore::result<pinned_db_file>::ok(std::move(pinned));
}

qcore::result<pinned_db_file> verify_database_path_no_reparse(
    const std::filesystem::path& path) {
  const std::filesystem::path parent = path.parent_path();
  if (!parent.empty()) {
    std::error_code parent_ec;
    const auto parent_status = std::filesystem::symlink_status(parent, parent_ec);
    if (parent_ec && parent_ec != std::errc::no_such_file_or_directory) {
      return qcore::result<pinned_db_file>::err(qcore::make_error(
          errors::kStorageIoFailed,
          "cannot stat database parent directory: " + parent_ec.message(),
          kCategory));
    }
    if (!parent_ec && std::filesystem::is_symlink(parent_status)) {
      return qcore::result<pinned_db_file>::err(qcore::make_error(
          qcore::security::errors::kSecurityReparsePointRejected,
          "database parent directory is a symlink or reparse point",
          kCategory));
    }
    if (!parent_ec && std::filesystem::exists(parent_status) &&
        !std::filesystem::is_directory(parent_status)) {
      return qcore::result<pinned_db_file>::err(qcore::make_error(
          errors::kStorageIoFailed,
          "database parent path is not a directory", kCategory));
    }
  }
  auto main_ok = verify_single_file_no_reparse(path, "database file", true);
  if (!main_ok.has_value()) {
    return main_ok;
  }
  for (const char* suffix : {"-wal", "-shm", "-journal"}) {
    std::filesystem::path sidecar = path;
    sidecar += suffix;
    auto sidecar_ok =
        verify_single_file_no_reparse(sidecar, "database sidecar", false);
    if (!sidecar_ok.has_value()) {
      return qcore::result<pinned_db_file>::err(sidecar_ok.error());
    }
  }
  return main_ok;
}

}  // namespace

qcore::result<database> database::open(
    const std::filesystem::path& path,
    std::uint32_t max_supported_schema_version) {
  // D7: hold the verified file handle open across both sqlite3_open_v2 calls
  // (preventing delete/rename/symlink-swap on Windows and recording dev/ino
  // on POSIX), and re-verify the exact file SQLite opened before any PRAGMA.
  auto pinned_res = verify_database_path_no_reparse(path);
  if (!pinned_res.has_value()) {
    return qcore::result<database>::err(pinned_res.error());
  }
  pinned_db_file pinned = std::move(pinned_res).take_value();
  const std::string utf8_path = path_to_utf8(path);
  bool exists = false;
  std::error_code stat_ec;
  const auto status = std::filesystem::symlink_status(path, stat_ec);
  if (stat_ec && stat_ec != std::errc::no_such_file_or_directory) {
    return qcore::result<database>::err(qcore::make_error(
        errors::kStorageIoFailed,
        "cannot stat database path: " + stat_ec.message(), kCategory));
  }
  if (!stat_ec && std::filesystem::exists(status)) {
    std::error_code size_ec;
    const auto file_bytes = std::filesystem::file_size(path, size_ec);
    if (size_ec && size_ec != std::errc::no_such_file_or_directory) {
      return qcore::result<database>::err(qcore::make_error(
          errors::kStorageIoFailed,
          "cannot read database size: " + size_ec.message(), kCategory));
    }
    exists = !size_ec && file_bytes > 0;
  }

  if (exists) {
    // Probe read-only first: a too-new database must be rejected with the
    // file byte-identical, which a read/write open (WAL checkpoint) could
    // violate.
    sqlite3* probe = nullptr;
    constexpr unsigned kProbeFlags =
        static_cast<unsigned>(SQLITE_OPEN_READONLY) |
        static_cast<unsigned>(SQLITE_OPEN_FULLMUTEX);
    int rc = sqlite3_open_v2(utf8_path.c_str(), &probe,
                             static_cast<int>(kProbeFlags), nullptr);
    if (rc != SQLITE_OK) {
      auto error = db_error(probe, map_sqlite_code(rc), "open failed");
      sqlite3_close_v2(probe);
      return qcore::result<database>::err(error);
    }
    auto probe_verified = pinned.verify_opened_sqlite(probe);
    if (!probe_verified.has_value()) {
      sqlite3_close_v2(probe);
      return qcore::result<database>::err(probe_verified.error());
    }
    auto version = query_single_int(probe, "PRAGMA user_version",
                                    "read user_version");
    if (!version.has_value()) {
      sqlite3_close_v2(probe);
      return qcore::result<database>::err(version.error());
    }
    if (version.value() < 0 ||
        static_cast<std::uint32_t>(version.value()) >
            max_supported_schema_version) {
      sqlite3_close_v2(probe);
      return qcore::result<database>::err(qcore::make_error(
          errors::kStorageSchemaTooNew,
          "database schema version " + std::to_string(version.value()) +
              " exceeds supported " +
              std::to_string(max_supported_schema_version),
          kCategory));
    }
    auto check = verify_quick_check(probe, errors::kStorageCorruptionDetected);
    sqlite3_close_v2(probe);
    if (!check.has_value()) {
      return qcore::result<database>::err(check.error());
    }
  }

  auto impl = std::make_shared<detail::database_impl>();
  impl->path = path;
  constexpr unsigned kOpenFlags =
      static_cast<unsigned>(SQLITE_OPEN_READWRITE) |
      static_cast<unsigned>(SQLITE_OPEN_CREATE) |
      static_cast<unsigned>(SQLITE_OPEN_FULLMUTEX);
  const int rc = sqlite3_open_v2(utf8_path.c_str(), &impl->db,
                                 static_cast<int>(kOpenFlags), nullptr);
  if (rc != SQLITE_OK) {
    return qcore::result<database>::err(
        db_error(impl->db, map_sqlite_code(rc), "open failed"));
  }
  auto opened_verified = pinned.verify_opened_sqlite(impl->db);
  if (!opened_verified.has_value()) {
    return qcore::result<database>::err(opened_verified.error());
  }
  pinned.reset();
  sqlite3* db = impl->db;

  // Enforce and verify each pragma by reading its returned value.
  auto journal = query_single_text(db, "PRAGMA journal_mode=WAL",
                                   "set journal_mode");
  if (!journal.has_value()) {
    return qcore::result<database>::err(journal.error());
  }
  if (journal.value() != "wal") {
    return qcore::result<database>::err(qcore::make_error(
        errors::kStorageDatabaseError,
        "journal_mode did not become WAL (got " + journal.value() + ")",
        kCategory));
  }
  struct int_pragma {
    const char* set_sql;
    const char* read_sql;
    std::int64_t expected;
    const char* name;
  };
  const int_pragma pragmas[] = {
      {"PRAGMA synchronous=FULL", "PRAGMA synchronous", 2, "synchronous"},
      {"PRAGMA foreign_keys=ON", "PRAGMA foreign_keys", 1, "foreign_keys"},
      {"PRAGMA busy_timeout=5000", "PRAGMA busy_timeout", 5000,
       "busy_timeout"},
  };
  for (const int_pragma& pragma : pragmas) {
    auto set = prepare_one(db, pragma.set_sql);
    if (!set.has_value()) {
      return qcore::result<database>::err(set.error());
    }
    auto ran = run_to_done(db, set.value(), pragma.name);
    sqlite3_finalize(set.value());
    if (!ran.has_value()) {
      return qcore::result<database>::err(ran.error());
    }
    auto read = query_single_int(db, pragma.read_sql, pragma.name);
    if (!read.has_value()) {
      return qcore::result<database>::err(read.error());
    }
    if (read.value() != pragma.expected) {
      return qcore::result<database>::err(qcore::make_error(
          errors::kStorageDatabaseError,
          std::string(pragma.name) + " did not take effect (got " +
              std::to_string(read.value()) + ")",
          kCategory));
    }
  }

  auto version = query_single_int(db, "PRAGMA user_version",
                                  "read user_version");
  if (!version.has_value()) {
    return qcore::result<database>::err(version.error());
  }
  impl->schema_version = static_cast<std::uint32_t>(version.value());

  auto check = verify_quick_check(db, errors::kStorageCorruptionDetected);
  if (!check.has_value()) {
    return qcore::result<database>::err(check.error());
  }

  database result;
  result.impl_ = std::move(impl);
  return qcore::result<database>::ok(std::move(result));
}

qcore::result<void> database::exec(std::string_view sql) {
  if (impl_ == nullptr || impl_->db == nullptr) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "database not open", kCategory));
  }
  return exec_raw(impl_->db, sql);
}

qcore::result<statement> database::prepare(std::string_view sql) {
  if (impl_ == nullptr || impl_->db == nullptr) {
    return qcore::result<statement>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "database not open", kCategory));
  }
  auto stmt = prepare_one(impl_->db, sql);
  if (!stmt.has_value()) {
    return qcore::result<statement>::err(stmt.error());
  }
  statement result;
  result.impl_ = std::make_unique<statement::impl>();
  result.impl_->owner = impl_;
  result.impl_->stmt = stmt.value();
  return qcore::result<statement>::ok(std::move(result));
}

qcore::result<transaction> database::begin_transaction() {
  if (impl_ == nullptr || impl_->db == nullptr) {
    return qcore::result<transaction>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "database not open", kCategory));
  }
  if (impl_->transaction_active) {
    return qcore::result<transaction>::err(qcore::make_error(
        errors::kStorageDatabaseError, "nested transactions are rejected",
        kCategory));
  }
  auto began = exec("BEGIN IMMEDIATE");
  if (!began.has_value()) {
    return qcore::result<transaction>::err(began.error());
  }
  impl_->transaction_active = true;
  transaction result(impl_);
  result.active_ = true;
  return qcore::result<transaction>::ok(std::move(result));
}

std::int64_t database::changes() const {
  if (impl_ == nullptr || impl_->db == nullptr) {
    return 0;
  }
  return sqlite3_changes(impl_->db);
}

std::int64_t database::last_insert_rowid() const {
  if (impl_ == nullptr || impl_->db == nullptr) {
    return 0;
  }
  return sqlite3_last_insert_rowid(impl_->db);
}

std::uint32_t database::schema_version() const {
  return impl_ == nullptr ? 0 : impl_->schema_version;
}

namespace {

qcore::result<void> run_wal_checkpoint_truncate(sqlite3* db) {
  // PRAGMA wal_checkpoint(TRUNCATE) returns (busy, log, checkpointed).
  // Read column 0 (`busy`) explicitly: if busy != 0, WAL frames were NOT
  // fully folded into the main file, so copying the main file would yield
  // a stale or inconsistent backup (STO-11).
  auto checkpoint = prepare_one(db, "PRAGMA wal_checkpoint(TRUNCATE)");
  if (!checkpoint.has_value()) {
    return qcore::result<void>::err(qcore::make_error(
        errors::kStorageBackupFailed,
        "wal_checkpoint failed: " + checkpoint.error().message, kCategory));
  }
  sqlite3_stmt* raw = checkpoint.value();
  const int rc = sqlite3_step(raw);
  if (rc != SQLITE_ROW) {
    auto err = db_error(db, errors::kStorageBackupFailed,
                        "wal_checkpoint did not return status row");
    sqlite3_finalize(raw);
    return qcore::result<void>::err(err);
  }
  const int busy = sqlite3_column_int(raw, 0);
  int tail_rc = sqlite3_step(raw);
  while (tail_rc == SQLITE_ROW) {
    tail_rc = sqlite3_step(raw);
  }
  sqlite3_finalize(raw);
  if (tail_rc != SQLITE_DONE) {
    return qcore::result<void>::err(
        db_error(db, errors::kStorageBackupFailed, "wal_checkpoint failed"));
  }
  if (busy != 0) {
    return qcore::result<void>::err(qcore::make_error(
        errors::kStorageBackupFailed,
        "wal_checkpoint(TRUNCATE) reported busy=1; backup aborted", kCategory));
  }
  return qcore::result<void>::ok();
}

qcore::result<void> write_verified_backup(
    sqlite3* db, const std::filesystem::path& db_path,
    std::uint32_t from_version, detail::io_backend& backend,
    const atomic_write_options& backup_options) {
  auto checkpointed = run_wal_checkpoint_truncate(db);
  if (!checkpointed.has_value()) {
    return checkpointed;
  }

  std::ifstream input(db_path, std::ios::binary);
  if (!input) {
    return qcore::result<void>::err(qcore::make_error(
        errors::kStorageBackupFailed, "cannot read database file for backup",
        kCategory));
  }

  // Build the backup path from the original filename itself: operator+=
  // appends an ASCII-only suffix to the native filename, so a non-ASCII
  // (e.g. Arabic) database name is preserved exactly.
  const std::string suffix_base = ".pre-migration-v" +
                                  std::to_string(from_version) + "-" +
                                  utc_timestamp_now();
  std::filesystem::path backup_path = db_path;
  backup_path += suffix_base + ".bak";
  // Use non-throwing std::filesystem::exists(..., ec) so filesystem errors
  // return kStorageBackupFailed instead of throwing (STO-14).
  std::error_code ec;
  bool exists = std::filesystem::exists(backup_path, ec);
  if (ec) {
    return qcore::result<void>::err(qcore::make_error(
        errors::kStorageBackupFailed,
        "backup path check failed: " + ec.message(), kCategory));
  }
  for (int suffix = 2; exists; ++suffix) {
    backup_path = db_path;
    backup_path += suffix_base + "-" + std::to_string(suffix) + ".bak";
    exists = std::filesystem::exists(backup_path, ec);
    if (ec) {
      return qcore::result<void>::err(qcore::make_error(
          errors::kStorageBackupFailed,
          "backup path check failed: " + ec.message(), kCategory));
    }
  }

  // Copy in 1 MiB chunks into a same-directory temp file, then rename
  // atomically via atomic_file's shared replace_with_retry helper (STO-15).
  static std::atomic<std::uint64_t> temp_counter{0};
  std::filesystem::path temp_path = backup_path;
  temp_path += ".qtmp-" + std::to_string(backend.process_id()) + "-" +
               std::to_string(temp_counter.fetch_add(1));
  auto created = backend.create_new(temp_path);
  if (!created.has_value()) {
    return qcore::result<void>::err(qcore::make_error(
        errors::kStorageBackupFailed,
        "backup temp create failed: " + created.error().message, kCategory));
  }
  auto handle = std::move(created).take_value();
  constexpr std::size_t kChunkSize = std::size_t{1024} * 1024;
  std::vector<std::uint8_t> chunk(kChunkSize);
  bool copy_failed = false;
  std::string copy_error;
  while (input) {
    input.read(reinterpret_cast<char*>(chunk.data()),
               static_cast<std::streamsize>(chunk.size()));
    const std::streamsize read_count = input.gcount();
    if (read_count > 0) {
      auto wrote = backend.write_all(
          handle, std::span<const std::uint8_t>(
                      chunk.data(), static_cast<std::size_t>(read_count)));
      if (!wrote.has_value()) {
        copy_failed = true;
        copy_error = wrote.error().message;
        break;
      }
    }
  }
  if (input.bad()) {
    copy_failed = true;
    copy_error = "database read failed during backup";
  }
  if (!copy_failed) {
    auto flushed = backend.flush(handle);
    if (!flushed.has_value()) {
      copy_failed = true;
      copy_error = flushed.error().message;
    }
  }
  auto closed = backend.close(handle);
  if (!copy_failed && !closed.has_value()) {
    copy_failed = true;
    copy_error = closed.error().message;
  }
  if (copy_failed) {
    (void)backend.remove(temp_path);
    return qcore::result<void>::err(qcore::make_error(
        errors::kStorageBackupFailed, "backup copy failed: " + copy_error,
        kCategory));
  }
  auto replaced = detail::replace_with_retry(backend, temp_path, backup_path,
                                             backup_options);
  if (!replaced.has_value()) {
    (void)backend.remove(temp_path);
    return qcore::result<void>::err(qcore::make_error(
        errors::kStorageBackupFailed,
        "backup write failed: " + replaced.error().message, kCategory));
  }

  // Verify the backup before the migration is allowed to start.
  sqlite3* verify = nullptr;
  const std::string utf8_backup = path_to_utf8(backup_path);
  constexpr unsigned kVerifyFlags =
      static_cast<unsigned>(SQLITE_OPEN_READONLY) |
      static_cast<unsigned>(SQLITE_OPEN_FULLMUTEX);
  const int rc = sqlite3_open_v2(utf8_backup.c_str(), &verify,
                                 static_cast<int>(kVerifyFlags), nullptr);
  if (rc != SQLITE_OK) {
    auto error = db_error(verify, errors::kStorageBackupFailed,
                          "backup verification open failed");
    sqlite3_close_v2(verify);
    return qcore::result<void>::err(error);
  }
  auto check = verify_quick_check(verify, errors::kStorageBackupFailed);
  sqlite3_close_v2(verify);
  if (!check.has_value()) {
    return qcore::result<void>::err(qcore::make_error(
        errors::kStorageBackupFailed,
        "backup failed verification: " + check.error().message, kCategory));
  }
  return qcore::result<void>::ok();
}

}  // namespace

qcore::result<void> migrate_with_backend(
    database& db, const std::vector<migration>& migrations,
    detail::io_backend& backend, const atomic_write_options& backup_options) {
  if (db.impl_ == nullptr || db.impl_->db == nullptr) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "database not open", kCategory));
  }
  if (db.impl_->transaction_active) {
    return qcore::result<void>::err(qcore::make_error(
        errors::kStorageDatabaseError,
        "migrate inside a transaction is rejected", kCategory));
  }
  std::uint32_t previous = 0;
  for (const migration& step : migrations) {
    if (step.to_version == 0 || step.to_version <= previous) {
      return qcore::result<void>::err(qcore::make_error(
          qcore::errors::kInvalidArgument,
          "migrations must have strictly ascending non-zero to_version",
          kCategory));
    }
    previous = step.to_version;
  }
  const std::uint32_t supported_max = migrations.empty()
                                          ? db.impl_->schema_version
                                          : migrations.back().to_version;
  if (db.impl_->schema_version > supported_max) {
    return qcore::result<void>::err(qcore::make_error(
        errors::kStorageSchemaTooNew,
        "database schema version " + std::to_string(db.impl_->schema_version) +
            " exceeds supported " + std::to_string(supported_max),
        kCategory));
  }

  for (const migration& step : migrations) {
    if (step.to_version <= db.impl_->schema_version) {
      continue;
    }
    auto backup =
        write_verified_backup(db.impl_->db, db.impl_->path,
                              db.impl_->schema_version, backend, backup_options);
    if (!backup.has_value()) {
      return qcore::result<void>::err(backup.error());
    }
    auto txn = db.begin_transaction();
    if (!txn.has_value()) {
      return qcore::result<void>::err(qcore::make_error(
          errors::kStorageMigrationFailed,
          "cannot begin migration transaction: " + txn.error().message,
          kCategory));
    }
    transaction active = std::move(txn).take_value();
    for (const std::string& sql : step.statements) {
      auto ran = db.exec(sql);
      if (!ran.has_value()) {
        (void)active.rollback();
        return qcore::result<void>::err(qcore::make_error(
            errors::kStorageMigrationFailed,
            "migration to version " + std::to_string(step.to_version) +
                " failed and was rolled back: " + ran.error().message,
            kCategory));
      }
    }
    std::array<char, 48> version_sql{};
    std::snprintf(version_sql.data(), version_sql.size(),
                  "PRAGMA user_version = %u", step.to_version);
    auto versioned = db.exec(version_sql.data());
    if (!versioned.has_value()) {
      (void)active.rollback();
      return qcore::result<void>::err(qcore::make_error(
          errors::kStorageMigrationFailed,
          "cannot set user_version: " + versioned.error().message, kCategory));
    }
    auto committed = active.commit();
    if (!committed.has_value()) {
      (void)active.rollback();
      return qcore::result<void>::err(qcore::make_error(
          errors::kStorageMigrationFailed,
          "migration commit failed: " + committed.error().message, kCategory));
    }
    db.impl_->schema_version = step.to_version;
  }
  return qcore::result<void>::ok();
}

namespace detail {

qcore::result<void> migrate_with_backend(
    database& db, const std::vector<migration>& migrations,
    io_backend& backend, const atomic_write_options& backup_options) {
  return qcore::storage::migrate_with_backend(db, migrations, backend,
                                              backup_options);
}

}  // namespace detail

qcore::result<void> database::migrate(
    const std::vector<migration>& migrations,
    const atomic_write_options& backup_options) {
  return qcore::storage::migrate_with_backend(
      *this, migrations, detail::default_io_backend(), backup_options);
}

qcore::result<void> statement::bind_int64(int index, std::int64_t value) {
  if (impl_ == nullptr || impl_->stmt == nullptr || !impl_->owner) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "statement not prepared", kCategory));
  }
  const int rc = sqlite3_bind_int64(impl_->stmt, index, value);
  if (rc != SQLITE_OK) {
    return qcore::result<void>::err(
        db_error(impl_->owner->db, map_sqlite_code(rc), "bind_int64 failed"));
  }
  return qcore::result<void>::ok();
}

qcore::result<void> statement::bind_double(int index, double value) {
  if (impl_ == nullptr || impl_->stmt == nullptr || !impl_->owner) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "statement not prepared", kCategory));
  }
  const int rc = sqlite3_bind_double(impl_->stmt, index, value);
  if (rc != SQLITE_OK) {
    return qcore::result<void>::err(
        db_error(impl_->owner->db, map_sqlite_code(rc), "bind_double failed"));
  }
  return qcore::result<void>::ok();
}

qcore::result<void> statement::bind_text(int index, std::string_view value) {
  if (impl_ == nullptr || impl_->stmt == nullptr || !impl_->owner) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "statement not prepared", kCategory));
  }
  auto len = detail::checked_int_size(value.size(), "bind_text");
  if (!len.has_value()) {
    return qcore::result<void>::err(len.error());
  }
  const std::string value_copy(value);
  const int rc = sqlite3_bind_text(
      impl_->stmt, index, value_copy.c_str(), len.value(),
      transient_destructor());
  if (rc != SQLITE_OK) {
    return qcore::result<void>::err(
        db_error(impl_->owner->db, map_sqlite_code(rc), "bind_text failed"));
  }
  return qcore::result<void>::ok();
}

qcore::result<void> statement::bind_blob(int index,
                                         std::span<const std::byte> value) {
  if (impl_ == nullptr || impl_->stmt == nullptr || !impl_->owner) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "statement not prepared", kCategory));
  }
  auto len = detail::checked_int_size(value.size(), "bind_blob");
  if (!len.has_value()) {
    return qcore::result<void>::err(len.error());
  }
  const int rc = sqlite3_bind_blob(
      impl_->stmt, index, value.data(), len.value(), transient_destructor());
  if (rc != SQLITE_OK) {
    return qcore::result<void>::err(
        db_error(impl_->owner->db, map_sqlite_code(rc), "bind_blob failed"));
  }
  return qcore::result<void>::ok();
}

qcore::result<void> statement::bind_null(int index) {
  if (impl_ == nullptr || impl_->stmt == nullptr || !impl_->owner) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "statement not prepared", kCategory));
  }
  const int rc = sqlite3_bind_null(impl_->stmt, index);
  if (rc != SQLITE_OK) {
    return qcore::result<void>::err(
        db_error(impl_->owner->db, map_sqlite_code(rc), "bind_null failed"));
  }
  return qcore::result<void>::ok();
}

qcore::result<bool> statement::step() {
  if (impl_ == nullptr || impl_->stmt == nullptr || !impl_->owner) {
    return qcore::result<bool>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "statement not prepared", kCategory));
  }
  const int rc = sqlite3_step(impl_->stmt);
  if (rc == SQLITE_ROW) {
    return qcore::result<bool>::ok(true);
  }
  if (rc == SQLITE_DONE) {
    return qcore::result<bool>::ok(false);
  }
  return qcore::result<bool>::err(
      db_error(impl_->owner->db, map_sqlite_code(rc), "step failed"));
}

qcore::result<void> statement::reset() {
  if (impl_ == nullptr || impl_->stmt == nullptr || !impl_->owner) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "statement not prepared", kCategory));
  }
  sqlite3_reset(impl_->stmt);
  const int rc = sqlite3_clear_bindings(impl_->stmt);
  if (rc != SQLITE_OK) {
    return qcore::result<void>::err(
        db_error(impl_->owner->db, map_sqlite_code(rc), "reset failed"));
  }
  return qcore::result<void>::ok();
}

bool statement::column_is_null(int index) const {
  if (impl_ == nullptr || impl_->stmt == nullptr) {
    return true;
  }
  return sqlite3_column_type(impl_->stmt, index) == SQLITE_NULL;
}

std::int64_t statement::column_int64(int index) const {
  if (impl_ == nullptr || impl_->stmt == nullptr) {
    return 0;
  }
  return sqlite3_column_int64(impl_->stmt, index);
}

double statement::column_double(int index) const {
  if (impl_ == nullptr || impl_->stmt == nullptr) {
    return 0.0;
  }
  return sqlite3_column_double(impl_->stmt, index);
}

std::string_view statement::column_text(int index) const {
  if (impl_ == nullptr || impl_->stmt == nullptr) {
    return {};
  }
  const unsigned char* text = sqlite3_column_text(impl_->stmt, index);
  const int bytes = sqlite3_column_bytes(impl_->stmt, index);
  if (text == nullptr || bytes <= 0) {
    return {};
  }
  return std::string_view(reinterpret_cast<const char*>(text),
                          static_cast<std::size_t>(bytes));
}

std::span<const std::byte> statement::column_blob(int index) const {
  if (impl_ == nullptr || impl_->stmt == nullptr) {
    return {};
  }
  const void* blob = sqlite3_column_blob(impl_->stmt, index);
  const int bytes = sqlite3_column_bytes(impl_->stmt, index);
  if (blob == nullptr || bytes <= 0) {
    return {};
  }
  return std::span<const std::byte>(static_cast<const std::byte*>(blob),
                                    static_cast<std::size_t>(bytes));
}

}  // namespace qcore::storage
