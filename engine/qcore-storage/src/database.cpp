// qcore::storage::database implementation (Phase 05 PR 4). All SQLite and
// platform details live here; the public header stays pure C++20.
#include "qcore/storage/database.hpp"

#include <sqlite3.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <utility>

#include "qcore/storage/atomic_file.hpp"

#include "io_backend.hpp"
#include "qcore/storage/errors.hpp"

namespace qcore::storage {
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
  sqlite3_stmt* stmt = nullptr;
  const char* tail = nullptr;
  const int rc = sqlite3_prepare_v2(db, sql.data(),
                                    static_cast<int>(sql.size()), &stmt, &tail);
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
    return qcore::result<std::string>::err(db_error(db, map_sqlite_code(rc), what));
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
    return qcore::result<std::int64_t>::err(db_error(db, map_sqlite_code(rc), what));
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
    return qcore::result<void>::err(qcore::make_error(failure_code,
                             "quick_check reported corruption: " +
                                 result.value(),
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

struct database::impl {
  impl() = default;
  impl(const impl&) = delete;
  impl& operator=(const impl&) = delete;
  impl(impl&&) = delete;
  impl& operator=(impl&&) = delete;

  sqlite3* db = nullptr;
  std::filesystem::path path;
  std::uint32_t schema_version = 0;
  bool transaction_active = false;

  ~impl() {
    if (db != nullptr) {
      sqlite3_close(db);
    }
  }
};

struct statement::impl {
  impl() = default;
  impl(const impl&) = delete;
  impl& operator=(const impl&) = delete;
  impl(impl&&) = delete;
  impl& operator=(impl&&) = delete;

  sqlite3_stmt* stmt = nullptr;
  sqlite3* db = nullptr;

  ~impl() {
    if (stmt != nullptr) {
      sqlite3_finalize(stmt);
    }
  }
};

database::database(database&& other) noexcept = default;
database& database::operator=(database&& other) noexcept = default;
database::~database() = default;

statement::statement(statement&& other) noexcept = default;
statement& statement::operator=(statement&& other) noexcept = default;
statement::~statement() = default;

transaction::transaction(transaction&& other) noexcept
    : owner_(other.owner_),
      active_(other.active_),
      rollback_failed_(other.rollback_failed_) {
  other.owner_ = nullptr;
  other.active_ = false;
}

transaction& transaction::operator=(transaction&& other) noexcept {
  if (this != &other) {
    if (active_) {
      rollback_noexcept();
    }
    owner_ = other.owner_;
    active_ = other.active_;
    rollback_failed_ = rollback_failed_ || other.rollback_failed_;
    other.owner_ = nullptr;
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
// move assignment). Executes the constant ROLLBACK; text through
// sqlite3_exec directly — no std::string, no result/error construction,
// no allocation. Wrapped in try/catch so nothing can escape; a failure
// is recorded in rollback_failed_ instead of thrown. The fallible
// rollback() remains the API for callers that need the error.
void transaction::rollback_noexcept() noexcept {
  active_ = false;
  try {
    if (owner_ == nullptr || owner_->impl_ == nullptr ||
        owner_->impl_->db == nullptr) {
      rollback_failed_ = true;
      return;
    }
    owner_->impl_->transaction_active = false;
    const int rc = sqlite3_exec(owner_->impl_->db, "ROLLBACK;", nullptr,
                                nullptr, nullptr);
    if (rc != SQLITE_OK) {
      rollback_failed_ = true;
    }
  } catch (...) {
    rollback_failed_ = true;
  }
}

qcore::result<void> transaction::commit() {
  if (!active_ || owner_ == nullptr || owner_->impl_ == nullptr) {
    return qcore::result<void>::err(qcore::make_error(qcore::errors::kInvalidArgument,
                             "commit on inactive transaction", kCategory));
  }
  auto result = owner_->exec("COMMIT");
  if (result.has_value()) {
    active_ = false;
    owner_->impl_->transaction_active = false;
  }
  return result;
}

qcore::result<void> transaction::rollback() {
  if (!active_ || owner_ == nullptr || owner_->impl_ == nullptr) {
    return qcore::result<void>::ok();
  }
  auto result = owner_->exec("ROLLBACK");
  active_ = false;
  owner_->impl_->transaction_active = false;
  return result;
}

qcore::result<database> database::open(
    const std::filesystem::path& path,
    std::uint32_t max_supported_schema_version) {
  const std::string utf8_path = path_to_utf8(path);
  std::error_code ec;
  const bool exists = std::filesystem::exists(path, ec) &&
                      std::filesystem::file_size(path, ec) > 0;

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
      sqlite3_close(probe);
      return qcore::result<database>::err(error);
    }
    auto version = query_single_int(probe, "PRAGMA user_version",
                                    "read user_version");
    if (!version.has_value()) {
      sqlite3_close(probe);
      return qcore::result<database>::err(version.error());
    }
    if (version.value() < 0 ||
        static_cast<std::uint32_t>(version.value()) >
            max_supported_schema_version) {
      sqlite3_close(probe);
      return qcore::result<database>::err(qcore::make_error(
          errors::kStorageSchemaTooNew,
          "database schema version " + std::to_string(version.value()) +
              " exceeds supported " +
              std::to_string(max_supported_schema_version),
          kCategory));
    }
    auto check = verify_quick_check(probe, errors::kStorageCorruptionDetected);
    sqlite3_close(probe);
    if (!check.has_value()) {
      return qcore::result<database>::err(check.error());
    }
  }

  auto impl = std::make_unique<database::impl>();
  impl->path = path;
  constexpr unsigned kOpenFlags =
      static_cast<unsigned>(SQLITE_OPEN_READWRITE) |
      static_cast<unsigned>(SQLITE_OPEN_CREATE) |
      static_cast<unsigned>(SQLITE_OPEN_FULLMUTEX);
  const int rc = sqlite3_open_v2(utf8_path.c_str(), &impl->db,
                                 static_cast<int>(kOpenFlags), nullptr);
  if (rc != SQLITE_OK) {
    return qcore::result<database>::err(db_error(impl->db, map_sqlite_code(rc), "open failed"));
  }
  sqlite3* db = impl->db;

  // Enforce and verify each pragma by reading its returned value.
  auto journal = query_single_text(db, "PRAGMA journal_mode=WAL",
                                   "set journal_mode");
  if (!journal.has_value()) {
    return qcore::result<database>::err(journal.error());
  }
  if (journal.value() != "wal") {
    return qcore::result<database>::err(qcore::make_error(errors::kStorageDatabaseError,
                             "journal_mode did not become WAL (got " +
                                 journal.value() + ")",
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
      return qcore::result<database>::err(qcore::make_error(errors::kStorageDatabaseError,
                               std::string(pragma.name) +
                                   " did not take effect (got " +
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
    return qcore::result<void>::err(qcore::make_error(qcore::errors::kInvalidArgument, "database not open",
                             kCategory));
  }
  auto stmt = prepare_one(impl_->db, sql);
  if (!stmt.has_value()) {
    return qcore::result<void>::err(stmt.error());
  }
  auto ran = run_to_done(impl_->db, stmt.value(), "exec failed");
  sqlite3_finalize(stmt.value());
  return ran;
}

qcore::result<statement> database::prepare(std::string_view sql) {
  if (impl_ == nullptr || impl_->db == nullptr) {
    return qcore::result<statement>::err(qcore::make_error(qcore::errors::kInvalidArgument, "database not open",
                             kCategory));
  }
  auto stmt = prepare_one(impl_->db, sql);
  if (!stmt.has_value()) {
    return qcore::result<statement>::err(stmt.error());
  }
  statement result;
  result.impl_ = std::make_unique<statement::impl>();
  result.impl_->stmt = stmt.value();
  result.impl_->db = impl_->db;
  return qcore::result<statement>::ok(std::move(result));
}

qcore::result<transaction> database::begin_transaction() {
  if (impl_ == nullptr || impl_->db == nullptr) {
    return qcore::result<transaction>::err(qcore::make_error(qcore::errors::kInvalidArgument, "database not open",
                             kCategory));
  }
  if (impl_->transaction_active) {
    return qcore::result<transaction>::err(qcore::make_error(errors::kStorageDatabaseError,
                             "nested transactions are rejected", kCategory));
  }
  auto began = exec("BEGIN IMMEDIATE");
  if (!began.has_value()) {
    return qcore::result<transaction>::err(began.error());
  }
  impl_->transaction_active = true;
  transaction result(this);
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

qcore::result<void> write_verified_backup(sqlite3* db,
                                          const std::filesystem::path& db_path,
                                          std::uint32_t from_version) {
  // Fold the WAL into the main file so the byte copy is complete.
  auto checkpoint = prepare_one(db, "PRAGMA wal_checkpoint(TRUNCATE)");
  if (!checkpoint.has_value()) {
    return qcore::result<void>::err(qcore::make_error(errors::kStorageBackupFailed,
                             "wal_checkpoint failed: " +
                                 checkpoint.error().message,
                             kCategory));
  }
  auto ran = run_to_done(db, checkpoint.value(), "wal_checkpoint");
  sqlite3_finalize(checkpoint.value());
  if (!ran.has_value()) {
    return qcore::result<void>::err(qcore::make_error(errors::kStorageBackupFailed,
                             "wal_checkpoint failed: " + ran.error().message,
                             kCategory));
  }

  std::ifstream input(db_path, std::ios::binary);
  if (!input) {
    return qcore::result<void>::err(qcore::make_error(errors::kStorageBackupFailed,
                             "cannot read database file for backup",
                             kCategory));
  }

  // Build the backup path from the original filename itself: operator+=
  // appends an ASCII-only suffix to the native filename, so a non-ASCII
  // (e.g. Arabic) database name is preserved exactly — no narrow-string
  // conversion of the filename ever happens.
  const std::string suffix_base = ".pre-migration-v" +
                                  std::to_string(from_version) + "-" +
                                  utc_timestamp_now();
  std::filesystem::path backup_path = db_path;
  backup_path += suffix_base + ".bak";
  for (int suffix = 2; std::filesystem::exists(backup_path); ++suffix) {
    backup_path = db_path;
    backup_path += suffix_base + "-" + std::to_string(suffix) + ".bak";
  }

  // Copy in 1 MiB chunks into a same-directory temp file, then rename
  // atomically with the io_backend replace mechanism atomic_file uses
  // (same bounded retry budget: 10 attempts, 25ms x2 backoff capped at
  // 200ms, retrying sharing violations and access-denied).
  auto& backend = detail::default_io_backend();
  static std::atomic<std::uint64_t> temp_counter{0};
  std::filesystem::path temp_path = backup_path;
  temp_path += ".qtmp-" + std::to_string(backend.process_id()) + "-" +
               std::to_string(temp_counter.fetch_add(1));
  auto created = backend.create_new(temp_path);
  if (!created.has_value()) {
    return qcore::result<void>::err(qcore::make_error(errors::kStorageBackupFailed,
                             "backup temp create failed: " +
                                 created.error().message,
                             kCategory));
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
    return qcore::result<void>::err(qcore::make_error(errors::kStorageBackupFailed,
                             "backup copy failed: " + copy_error, kCategory));
  }
  qcore::result<void> replaced =
      qcore::result<void>::err(qcore::make_error(errors::kStorageBackupFailed,
                                "backup rename not attempted", kCategory));
  int backoff_ms = 25;
  for (int attempt = 0; attempt < 10; ++attempt) {
    replaced = backend.replace(temp_path, backup_path);
    if (replaced.has_value()) {
      break;
    }
    const int code = replaced.error().code;
    const bool retryable = code == errors::kStorageSharingViolation ||
                           code == errors::kStorageAccessDenied;
    if (!retryable || attempt == 9) {
      break;
    }
    backend.sleep_ms(backoff_ms);
    backoff_ms = backoff_ms * 2 > 200 ? 200 : backoff_ms * 2;
  }
  if (!replaced.has_value()) {
    (void)backend.remove(temp_path);
    return qcore::result<void>::err(qcore::make_error(errors::kStorageBackupFailed,
                             "backup write failed: " +
                                 replaced.error().message,
                             kCategory));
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
    sqlite3_close(verify);
    return qcore::result<void>::err(error);
  }
  auto check = verify_quick_check(verify, errors::kStorageBackupFailed);
  sqlite3_close(verify);
  if (!check.has_value()) {
    return qcore::result<void>::err(qcore::make_error(errors::kStorageBackupFailed,
                             "backup failed verification: " +
                                 check.error().message,
                             kCategory));
  }
  return qcore::result<void>::ok();
}

}  // namespace

qcore::result<void> database::migrate(
    const std::vector<migration>& migrations) {
  if (impl_ == nullptr || impl_->db == nullptr) {
    return qcore::result<void>::err(qcore::make_error(qcore::errors::kInvalidArgument, "database not open",
                             kCategory));
  }
  if (impl_->transaction_active) {
    return qcore::result<void>::err(qcore::make_error(errors::kStorageDatabaseError,
                             "migrate inside a transaction is rejected",
                             kCategory));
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
  const std::uint32_t supported_max =
      migrations.empty() ? impl_->schema_version : migrations.back().to_version;
  if (impl_->schema_version > supported_max) {
    return qcore::result<void>::err(qcore::make_error(errors::kStorageSchemaTooNew,
                             "database schema version " +
                                 std::to_string(impl_->schema_version) +
                                 " exceeds supported " +
                                 std::to_string(supported_max),
                             kCategory));
  }

  for (const migration& step : migrations) {
    if (step.to_version <= impl_->schema_version) {
      continue;
    }
    auto backup = write_verified_backup(impl_->db, impl_->path,
                                        impl_->schema_version);
    if (!backup.has_value()) {
      return qcore::result<void>::err(backup.error());
    }
    auto txn = begin_transaction();
    if (!txn.has_value()) {
      return qcore::result<void>::err(qcore::make_error(errors::kStorageMigrationFailed,
                               "cannot begin migration transaction: " +
                                   txn.error().message,
                               kCategory));
    }
    transaction active = std::move(txn).take_value();
    for (const std::string& sql : step.statements) {
      auto ran = exec(sql);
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
    // PRAGMA does not accept bound parameters, so this snprintf is the
    // single allowed exception to the no-text-built-SQL rule. The value
    // is an unsigned integer from the validated, strictly ascending
    // migration list — never caller-controlled text.
    std::snprintf(version_sql.data(), version_sql.size(),
                  "PRAGMA user_version = %u", step.to_version);
    auto versioned = exec(version_sql.data());
    if (!versioned.has_value()) {
      (void)active.rollback();
      return qcore::result<void>::err(qcore::make_error(errors::kStorageMigrationFailed,
                               "cannot set user_version: " +
                                   versioned.error().message,
                               kCategory));
    }
    auto committed = active.commit();
    if (!committed.has_value()) {
      (void)active.rollback();
      return qcore::result<void>::err(qcore::make_error(errors::kStorageMigrationFailed,
                               "migration commit failed: " +
                                   committed.error().message,
                               kCategory));
    }
    impl_->schema_version = step.to_version;
  }
  return qcore::result<void>::ok();
}

qcore::result<void> statement::bind_int64(int index, std::int64_t value) {
  if (impl_ == nullptr || impl_->stmt == nullptr) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "statement not prepared", kCategory));
  }
  const int rc = sqlite3_bind_int64(impl_->stmt, index, value);
  if (rc != SQLITE_OK) {
    return qcore::result<void>::err(
        db_error(impl_->db, map_sqlite_code(rc), "bind_int64 failed"));
  }
  return qcore::result<void>::ok();
}

qcore::result<void> statement::bind_double(int index, double value) {
  if (impl_ == nullptr || impl_->stmt == nullptr) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "statement not prepared", kCategory));
  }
  const int rc = sqlite3_bind_double(impl_->stmt, index, value);
  if (rc != SQLITE_OK) {
    return qcore::result<void>::err(
        db_error(impl_->db, map_sqlite_code(rc), "bind_double failed"));
  }
  return qcore::result<void>::ok();
}

qcore::result<void> statement::bind_text(int index, std::string_view value) {
  if (impl_ == nullptr || impl_->stmt == nullptr) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "statement not prepared", kCategory));
  }
  const int rc = sqlite3_bind_text(
      impl_->stmt, index, value.data(), static_cast<int>(value.size()),
      transient_destructor());
  if (rc != SQLITE_OK) {
    return qcore::result<void>::err(
        db_error(impl_->db, map_sqlite_code(rc), "bind_text failed"));
  }
  return qcore::result<void>::ok();
}

qcore::result<void> statement::bind_blob(int index,
                                         std::span<const std::byte> value) {
  if (impl_ == nullptr || impl_->stmt == nullptr) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "statement not prepared", kCategory));
  }
  const int rc = sqlite3_bind_blob(
      impl_->stmt, index, value.data(), static_cast<int>(value.size()),
      transient_destructor());
  if (rc != SQLITE_OK) {
    return qcore::result<void>::err(
        db_error(impl_->db, map_sqlite_code(rc), "bind_blob failed"));
  }
  return qcore::result<void>::ok();
}

qcore::result<void> statement::bind_null(int index) {
  if (impl_ == nullptr || impl_->stmt == nullptr) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "statement not prepared", kCategory));
  }
  const int rc = sqlite3_bind_null(impl_->stmt, index);
  if (rc != SQLITE_OK) {
    return qcore::result<void>::err(
        db_error(impl_->db, map_sqlite_code(rc), "bind_null failed"));
  }
  return qcore::result<void>::ok();
}

qcore::result<bool> statement::step() {
  if (impl_ == nullptr || impl_->stmt == nullptr) {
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
      db_error(impl_->db, map_sqlite_code(rc), "step failed"));
}

qcore::result<void> statement::reset() {
  if (impl_ == nullptr || impl_->stmt == nullptr) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "statement not prepared", kCategory));
  }
  sqlite3_reset(impl_->stmt);
  const int rc = sqlite3_clear_bindings(impl_->stmt);
  if (rc != SQLITE_OK) {
    return qcore::result<void>::err(
        db_error(impl_->db, map_sqlite_code(rc), "reset failed"));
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
  if (text == nullptr) {
    return {};
  }
  const int bytes = sqlite3_column_bytes(impl_->stmt, index);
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
