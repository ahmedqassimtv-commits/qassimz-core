// qcore::storage::database — SQLite wrapper (Phase 05 PR 4, decision D6:
// core features only, no FTS5/RTREE in v1).
//
// Contract:
//   - open() enforces AND verifies (by reading the returned PRAGMA values,
//     never by trusting execution) journal_mode=WAL, synchronous=FULL,
//     foreign_keys=ON, busy_timeout=5000. Any value not actually in effect
//     fails the open (fail-closed). open() also runs PRAGMA quick_check;
//     corruption fails the open with kStorageCorruptionDetected. quick_check
//     costs time proportional to database size on every open; that cost is
//     accepted deliberately (integrity_check is reserved for tests).
//   - Prepared statements only. Every SQL string passed to prepare()/exec()
//     must contain exactly one statement; a non-empty tail is rejected
//     instead of being silently ignored. Values are always bound, never
//     concatenated. All text is UTF-8.
//   - A database newer than the caller's supported schema version is
//     rejected at open with kStorageSchemaTooNew and the file is left
//     unmodified (the version is probed read-only before any read/write
//     open). No silent downgrade, no reinitialization.
//   - Migrations are transactional (one transaction per step) and each
//     step is preceded by an atomic, verified, never-overwritten backup.
//   - Lifetime: database::impl is shared with live statements via
//     std::shared_ptr and referenced weakly by transactions via
//     std::weak_ptr (STO-12), using sqlite3_close_v2() so destroying a
//     database while a statement is still alive never causes a UAF.
//   - Threading: a database (and its statements/transactions) is confined
//     to a single thread. It is NOT thread-safe for concurrent use; the
//     connection is opened serialized at the SQLite level only as a safety
//     net, not as a concurrency contract.
//
// Pure C++20 public header: no <sqlite3.h>, no <windows.h>, no vendor types.
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/result.hpp"
#include "qcore/storage/atomic_file.hpp"

namespace qcore::storage {

namespace detail {
struct database_impl;
class io_backend;
}  // namespace detail

class database;
class statement;

// RAII transaction: commit() is explicit; destruction without commit rolls
// back. Nesting is rejected (fail fast) instead of emulating savepoints.
class transaction {
 public:
  transaction() = default;
  transaction(const transaction&) = delete;
  transaction& operator=(const transaction&) = delete;
  transaction(transaction&& other) noexcept;
  transaction& operator=(transaction&& other) noexcept;
  ~transaction();

  // True when a no-throw rollback (destructor / move assignment) failed
  // to execute. The failure is recorded instead of thrown so those paths
  // stay genuinely no-throw; callers that need the error use rollback().
  bool rollback_failed() const noexcept { return rollback_failed_; }

  qcore::result<void> commit();
  // Rolls back explicitly; safe to call on an inactive transaction.
  qcore::result<void> rollback();

 private:
  void rollback_noexcept() noexcept;
  bool active() const noexcept { return active_; }

 private:
  friend class database;
  explicit transaction(std::weak_ptr<detail::database_impl> owner) noexcept
      : owner_(std::move(owner)) {}

  std::weak_ptr<detail::database_impl> owner_;
  bool active_ = false;
  bool rollback_failed_ = false;
};

// One prepared statement. Bind indices are 1-based (SQLite convention).
// Column views (text/blob) point into SQLite-owned memory and stay valid
// only until the next step()/reset().
class statement {
 public:
  statement() noexcept;
  statement(const statement&) = delete;
  statement& operator=(const statement&) = delete;
  statement(statement&& other) noexcept;
  statement& operator=(statement&& other) noexcept;
  ~statement();

  qcore::result<void> bind_int64(int index, std::int64_t value);
  qcore::result<void> bind_double(int index, double value);
  qcore::result<void> bind_text(int index, std::string_view value);
  qcore::result<void> bind_blob(int index, std::span<const std::byte> value);
  qcore::result<void> bind_null(int index);

  // Advances; returns true when a row is available, false when done.
  qcore::result<bool> step();
  qcore::result<void> reset();

  bool column_is_null(int index) const;
  std::int64_t column_int64(int index) const;
  double column_double(int index) const;
  std::string_view column_text(int index) const;
  std::span<const std::byte> column_blob(int index) const;

 private:
  friend class database;
  struct impl;
  std::unique_ptr<impl> impl_;
};

// One schema migration step: applied in its own transaction, ending at
// `to_version`. Each entry in `statements` must be a single SQL statement.
struct migration {
  std::uint32_t to_version = 0;
  std::vector<std::string> statements;
};

class database {
 public:
  database() = default;
  database(const database&) = delete;
  database& operator=(const database&) = delete;
  database(database&& other) noexcept;
  database& operator=(database&& other) noexcept;
  ~database();

  // Opens (creating if absent) the database at `path`. Rejects with
  // kStorageSchemaTooNew when the file's user_version exceeds
  // `max_supported_schema_version`, leaving the file unmodified.
  static qcore::result<database> open(
      const std::filesystem::path& path,
      std::uint32_t max_supported_schema_version);

  // Runs one statement that produces no rows (DDL, PRAGMA writes, DML
  // without RETURNING). Rejects multi-statement SQL.
  qcore::result<void> exec(std::string_view sql);

  qcore::result<statement> prepare(std::string_view sql);

  qcore::result<transaction> begin_transaction();

  std::int64_t changes() const;
  std::int64_t last_insert_rowid() const;
  std::uint32_t schema_version() const;

  // Applies every migration whose to_version exceeds the current
  // user_version, in list order (the list must be strictly ascending).
  // Before each step: an atomic backup named
  // <db>.pre-migration-v<from>-<UTC timestamp>.bak is written beside the
  // database, never overwritten, and verified with quick_check; a backup
  // failure aborts before the step starts (kStorageBackupFailed). A failed
  // step rolls back completely (kStorageMigrationFailed) and the database
  // stays on the previous version with its data intact.
  qcore::result<void> migrate(const std::vector<migration>& migrations,
                              const atomic_write_options& backup_options = {});

 private:
  friend class transaction;
  friend qcore::result<void> migrate_with_backend(
      database& db, const std::vector<migration>& migrations,
      detail::io_backend& backend,
      const atomic_write_options& backup_options);

  using impl = detail::database_impl;
  std::shared_ptr<impl> impl_;
};

}  // namespace qcore::storage
