// qcore::host::storage_runtime implementation (Phase 06 Step 1).
// See storage_runtime.hpp for the open order and the failure
// classification this file implements.
#include "qcore/host/storage_runtime.hpp"

#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <string>
#include <system_error>
#include <utility>

#include "qcore/security/authenticode.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/process_hardening.hpp"
#include "qcore/storage/errors.hpp"
#ifdef _WIN32
#include "qcore/ipc/transport.hpp"
#endif

namespace qcore::host {
namespace {

namespace storage_errors = qcore::storage::errors;

std::string path_text(const std::filesystem::path& path) {
  const std::u8string utf8 = path.u8string();
  return std::string(reinterpret_cast<const char*>(utf8.data()),
                     utf8.size());
}

// Preserves the original error code; appends the path the failure
// involved so the user-visible message names it, and classifies the
// error as a storage failure: every error leaving open() (and the
// record_* calls main() surfaces through host::create) carries
// category "qcore.host.storage" or "qcore.storage", which is what
// main() routes to the startup message box. Underlying errors with
// any other category (security DACL failures, "storage.database",
// kInternal, ...) are rewrapped with their code and message intact
// under "qcore.host.storage" so no storage failure can fall through
// to a silent exit.
qcore::error with_path(const qcore::error& error,
                       const std::filesystem::path& path) {
  const std::string category =
      (error.category == "qcore.storage" ||
       error.category == "qcore.host.storage")
          ? error.category
          : "qcore.host.storage";
  return qcore::make_error(
      error.code, error.message + " (path: " + path_text(path) + ")",
      category);
}

qcore::error storage_error(int code, const std::string& message) {
  return qcore::make_error(code, message, "qcore.host.storage");
}

// Creates and secures the storage root. Windows: the Phase 05
// secure_data_directory (protected DACL, reparse rejection) — its
// failure is unrecoverable. POSIX has no DACL API; the host ships
// on Windows, so the POSIX branch exists for tests and mirrors the
// intent with owner-only permissions.
qcore::result<void> secure_root(const std::filesystem::path& root) {
#ifdef _WIN32
  const qcore::result<void> secured =
      qcore::security::secure_data_directory(root);
  if (!secured.has_value()) {
    return qcore::result<void>::err(with_path(secured.error(), root));
  }
  return qcore::result<void>::ok();
#else
  std::error_code ec;
  std::filesystem::create_directories(root, ec);
  const bool is_dir = std::filesystem::is_directory(root, ec);
  if (!is_dir) {
    return qcore::result<void>::err(with_path(
        storage_error(storage_errors::kStorageIoFailed,
                      "could not create the storage directory"),
        root));
  }
  std::filesystem::permissions(root, std::filesystem::perms::owner_all,
                               std::filesystem::perm_options::replace,
                               ec);
  if (ec) {
    return qcore::result<void>::err(with_path(
        storage_error(storage_errors::kStorageIoFailed,
                      "could not restrict storage directory permissions"),
        root));
  }
  return qcore::result<void>::ok();
#endif
}

// ISO-8601 UTC timestamp ("2026-12-05T01:00:00Z") via a civil-date
// conversion — no CRT gmtime variants, identical on every platform.
std::string utc_now_iso8601() {
  const std::int64_t seconds =
      std::chrono::duration_cast<std::chrono::seconds>(
          std::chrono::system_clock::now().time_since_epoch())
          .count();
  const std::int64_t days = seconds / 86400;
  const std::int64_t day_seconds = seconds - days * 86400;
  // Howard Hinnant's civil_from_days (public-domain algorithm).
  const std::int64_t z = days + 719468;
  const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
  const std::uint64_t doe = static_cast<std::uint64_t>(z - era * 146097);
  const std::uint64_t yoe =
      (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const std::int64_t year = static_cast<std::int64_t>(yoe) + era * 400;
  const std::uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const std::uint64_t mp = (5 * doy + 2) / 153;
  const std::uint64_t day = doy - (153 * mp + 2) / 5 + 1;
  const std::uint64_t month = mp < 10 ? mp + 3 : mp - 9;
  const std::int64_t full_year = month <= 2 ? year + 1 : year;
  const std::int64_t hour = day_seconds / 3600;
  const std::int64_t minute = (day_seconds % 3600) / 60;
  const std::int64_t second = day_seconds % 60;
  char buffer[64];
  std::snprintf(buffer, sizeof(buffer), "%04lld-%02d-%02dT%02lld:%02lld:%02lldZ",
                static_cast<long long>(full_year),
                static_cast<int>(month), static_cast<int>(day),
                static_cast<long long>(hour),
                static_cast<long long>(minute),
                static_cast<long long>(second));
  return buffer;
}

std::uint32_t migration_target(
    const std::vector<qcore::storage::migration>& migrations) {
  std::uint32_t target = 0;
  for (const qcore::storage::migration& step : migrations) {
    if (step.to_version > target) {
      target = step.to_version;
    }
  }
  return target;
}

bool has_pending_op(const std::vector<qcore::storage::journal_pending_op>& ops,
                    const std::string& name) {
  for (const qcore::storage::journal_pending_op& op : ops) {
    if (op.op == name) {
      return true;
    }
  }
  return false;
}

// Revocation-check timestamp store over the persistent rollback
// guard (Phase 06 Step 3): the guard's store file already
// carries last_revocation_check next to the version counters
// (D7), so Authenticode's D2 offline policy reads and records
// through the same atomic persistence. A guard value of 0 means
// "never checked" and maps to nullopt (the policy fails closed
// on a missing timestamp). Record failures propagate as-is;
// verify_authenticode_* treats recording as best-effort
// bookkeeping and never lets it invalidate a verification.
class guard_revocation_store final
    : public qcore::security::revocation_timestamp_store {
 public:
  explicit guard_revocation_store(
      qcore::storage::persistent_rollback_guard& guard) noexcept
      : guard_(guard) {}

  qcore::result<std::optional<std::int64_t>>
  last_successful_revocation_check_utc() const override {
    const std::int64_t last = guard_.last_revocation_check();
    if (last <= 0) {
      return qcore::result<std::optional<std::int64_t>>::ok(std::nullopt);
    }
    return qcore::result<std::optional<std::int64_t>>::ok(last);
  }

  qcore::result<void> record_successful_revocation_check_utc(
      std::int64_t unix_seconds) override {
    return guard_.record_revocation_check(unix_seconds);
  }

 private:
  qcore::storage::persistent_rollback_guard& guard_;
};

}  // namespace

std::vector<qcore::storage::migration> host_migrations() {
  return {qcore::storage::migration{
      1,
      {"CREATE TABLE host_meta (key TEXT PRIMARY KEY, value TEXT NOT "
       "NULL)"}}};
}

storage_runtime::storage_runtime(
    qcore::storage::instance_lock lock,
    qcore::storage::recovery_journal journal,
    qcore::storage::settings_store settings,
    std::unique_ptr<qcore::storage::persistent_rollback_guard>
        rollback_guard,
    std::unique_ptr<qcore::security::revocation_timestamp_store>
        revocation_store,
    qcore::storage::database database,
    std::unique_ptr<qcore::storage::cache> cache,
    std::filesystem::path database_path,
    std::filesystem::path settings_path, bool previous_clean_shutdown,
    std::vector<std::string> degraded_notes)
    : lock_(std::move(lock)),
      journal_(std::move(journal)),
      settings_(std::move(settings)),
      rollback_guard_(std::move(rollback_guard)),
      revocation_store_(std::move(revocation_store)),
      database_(std::move(database)),
      cache_(std::move(cache)),
      database_path_(std::move(database_path)),
      settings_path_(std::move(settings_path)),
      previous_clean_shutdown_(previous_clean_shutdown),
      degraded_notes_(std::move(degraded_notes)) {}

storage_runtime::~storage_runtime() {
  // Reverse open order: cache first, then the database connection;
  // settings, journal, and the instance lock follow by member
  // declaration order (lock_ destructs last, so the single-instance
  // guard outlives every file it protects).
  cache_.reset();
  database_ = qcore::storage::database{};
}

qcore::security::revocation_timestamp_store&
storage_runtime::revocation_store() noexcept {
  return *revocation_store_;
}

qcore::result<std::unique_ptr<storage_runtime>> storage_runtime::open(
    const storage_runtime_options& options) {
  using runtime_result = qcore::result<std::unique_ptr<storage_runtime>>;
  if (options.root.empty()) {
    return runtime_result::err(storage_error(
        qcore::errors::kInvalidArgument, "storage root must not be empty"));
  }
  const std::filesystem::path& root = options.root;
  std::vector<std::string> notes;

  // 1. Secure the root before anything is written under it.
  const qcore::result<void> secured = secure_root(root);
  if (!secured.has_value()) {
    return runtime_result::err(secured.error());
  }

  // 2. Single instance: the lock is taken before any other storage
  // file is touched, so a second instance can never race the first.
  const std::filesystem::path lock_path = root / "instance.lock";
  qcore::result<qcore::storage::instance_lock> lock =
      qcore::storage::instance_lock::acquire(lock_path);
  if (!lock.has_value()) {
    return runtime_result::err(with_path(lock.error(), lock_path));
  }
  qcore::storage::instance_lock lock_value = std::move(lock).take_value();

  // 3. Recovery journal. A corrupt complete line quarantines the
  // file and fails the first open (STO-04); retry exactly once —
  // success degrades (history reset), a second failure refuses.
  const std::filesystem::path journal_path = root / "recovery.journal";
  qcore::result<qcore::storage::recovery_journal> journal =
      qcore::storage::recovery_journal::open(journal_path);
  bool journal_quarantined = false;
  if (!journal.has_value() &&
      journal.error().code == storage_errors::kStorageJournalCorrupt) {
    journal = qcore::storage::recovery_journal::open(journal_path);
    journal_quarantined = journal.has_value();
  }
  if (!journal.has_value()) {
    return runtime_result::err(with_path(journal.error(), journal_path));
  }
  qcore::storage::recovery_journal journal_value =
      std::move(journal).take_value();
  if (journal_quarantined) {
    notes.push_back(
        "recovery journal was corrupt and has been quarantined; journal "
        "history reset");
  }
  if (journal_value.torn_tail()) {
    notes.push_back(
        "recovery journal had a torn final line (truncated)");
  }
  const std::vector<qcore::storage::journal_pending_op> pending_at_open =
      journal_value.pending();
  const bool interrupted_migration =
      has_pending_op(pending_at_open, "db.migrate");

  // 4. Settings. A corrupt main file with a good backup recovers
  // (degraded); anything else refuses startup.
  const std::filesystem::path settings_path = root / "settings.json";
  qcore::result<qcore::storage::settings_store> settings =
      qcore::storage::settings_store::load(settings_path);
  if (!settings.has_value()) {
    return runtime_result::err(with_path(settings.error(), settings_path));
  }
  qcore::storage::settings_store settings_value =
      std::move(settings).take_value();
  if (settings_value.recovered_from_backup()) {
    notes.push_back(
        "settings recovered from backup (the main settings file was "
        "unreadable)");
  }

  // 5. Rollback guard (Phase 06 Step 3), before the database:
  // signature verification must not depend on database
  // availability (the guard is an independent DPAPI-protected
  // file, D7). An open failure refuses startup — running without
  // rollback state would silently accept rolled-back worker
  // manifests.
  const std::filesystem::path rollback_path = root / "rollback-state.qsec";
  qcore::result<std::unique_ptr<qcore::storage::persistent_rollback_guard>>
      rollback_guard =
          qcore::storage::persistent_rollback_guard::open(rollback_path);
  if (!rollback_guard.has_value()) {
    return runtime_result::err(with_path(rollback_guard.error(),
                                         rollback_path));
  }
  std::unique_ptr<qcore::storage::persistent_rollback_guard>
      rollback_guard_value = std::move(rollback_guard).take_value();
  auto revocation_store =
      std::make_unique<guard_revocation_store>(*rollback_guard_value);

  // 6. Database + migrations. The migration runs inside a journal
  // begin/complete pair so an interrupted migration is visible on
  // the next start; SQLite's per-step transaction + verified backup
  // is what makes completing it after the fact safe.
  const std::filesystem::path database_path = root / "qassimz.db";
  qcore::result<qcore::storage::database> database =
      qcore::storage::database::open(database_path,
                                     options.max_schema_version);
  if (!database.has_value()) {
    return runtime_result::err(with_path(database.error(), database_path));
  }
  qcore::storage::database database_value = std::move(database).take_value();
  const std::uint32_t target = migration_target(options.migrations);
  if (database_value.schema_version() < target) {
    const qcore::result<void> begun = journal_value.begin(
        "db.migrate",
        "from=" + std::to_string(database_value.schema_version()) +
            " to=" + std::to_string(target));
    if (!begun.has_value()) {
      return runtime_result::err(with_path(begun.error(), journal_path));
    }
    const qcore::result<void> migrated =
        database_value.migrate(options.migrations);
    if (!migrated.has_value()) {
      // The begin record stays pending on purpose: the next start
      // sees the interrupted migration instead of a clean journal.
      return runtime_result::err(with_path(migrated.error(), database_path));
    }
  }
  // Clear every db.migrate record: the interrupted one from a
  // previous run and, when a migration just ran, ours. A failed
  // completion only degrades: the migration itself is durable in
  // SQLite, and the stale record is recovered again next start.
  while (has_pending_op(journal_value.pending(), "db.migrate")) {
    const qcore::result<void> completed = journal_value.complete("db.migrate");
    if (!completed.has_value()) {
      notes.push_back("could not clear the migration journal record: " +
                      completed.error().message);
      break;
    }
  }
  if (interrupted_migration) {
    notes.push_back(
        "recovered an interrupted database migration (transactional "
        "migration completed)");
  }
  // Any other pending op belongs to a feature this runtime does not
  // own: name it, leave it pending.
  for (const qcore::storage::journal_pending_op& op : pending_at_open) {
    if (op.op != "db.migrate") {
      notes.push_back("recovery journal has an unfinished operation '" +
                      op.op + "' (" + op.detail +
                      "); left pending for its owner");
    }
  }

  // Previous clean-shutdown flag, read before record_start()
  // overwrites it. No row yet (first run) counts as clean: nothing
  // crashed.
  bool previous_clean = true;
  {
    qcore::result<qcore::storage::statement> query = database_value.prepare(
        "SELECT value FROM host_meta WHERE key = ?");
    if (!query.has_value()) {
      return runtime_result::err(with_path(query.error(), database_path));
    }
    qcore::storage::statement stmt = std::move(query).take_value();
    const qcore::result<void> bound = stmt.bind_text(1, "clean_shutdown");
    if (!bound.has_value()) {
      return runtime_result::err(with_path(bound.error(), database_path));
    }
    const qcore::result<bool> row = stmt.step();
    if (!row.has_value()) {
      return runtime_result::err(with_path(row.error(), database_path));
    }
    if (row.value()) {
      previous_clean = stmt.column_text(0) == "1";
    }
  }

  // 7. Cache last: the only degradable component. Its failure
  // disables the cache feature; everything above already succeeded.
  std::unique_ptr<qcore::storage::cache> cache;
  const std::filesystem::path cache_path = root / "cache";
  qcore::result<qcore::storage::cache> opened_cache =
      qcore::storage::cache::open(cache_path, options.cache);
  if (opened_cache.has_value()) {
    cache = std::make_unique<qcore::storage::cache>(
        std::move(opened_cache).take_value());
  } else {
    notes.push_back("cache is disabled (could not open the cache): " +
                    with_path(opened_cache.error(), cache_path).message);
  }

  auto runtime = std::unique_ptr<storage_runtime>(new (std::nothrow)
                                                      storage_runtime(
                                                          std::move(lock_value),
                                                          std::move(journal_value),
                                                          std::move(settings_value),
                                                          std::move(rollback_guard_value),
                                                          std::move(revocation_store),
                                                          std::move(database_value),
                                                          std::move(cache),
                                                          database_path,
                                                          settings_path,
                                                          previous_clean,
                                                          std::move(notes)));
  if (runtime == nullptr) {
    return runtime_result::err(with_path(
        storage_error(qcore::errors::kInternal, "out of memory"), root));
  }
  return runtime_result::ok(std::move(runtime));
}

storage_state storage_runtime::state() const {
  storage_state current;
  current.degraded = !degraded_notes_.empty();
  current.degraded_notes = degraded_notes_;
  current.info_notes = info_notes_;
  current.last_runtime_error = last_runtime_error_;
  current.runtime_error_episode = runtime_error_episode_;
  return current;
}

qcore::result<void> storage_runtime::probe() {
  if (closed_) {
    const qcore::error error = with_path(
        storage_error(storage_errors::kStorageIoFailed,
                      "storage_runtime is shut down; probe refused"),
        database_path_);
    note_runtime_error(error);
    return qcore::result<void>::err(error);
  }
  qcore::result<qcore::storage::statement> query = database_.prepare(
      "SELECT value FROM host_meta WHERE key = ?");
  if (!query.has_value()) {
    const qcore::error error = with_path(query.error(), database_path_);
    note_runtime_error(error);
    return qcore::result<void>::err(error);
  }
  qcore::storage::statement stmt = std::move(query).take_value();
  const qcore::result<void> bound = stmt.bind_text(1, "start_count");
  if (!bound.has_value()) {
    const qcore::error error = with_path(bound.error(), database_path_);
    note_runtime_error(error);
    return qcore::result<void>::err(error);
  }
  const qcore::result<bool> row = stmt.step();
  if (!row.has_value()) {
    const qcore::error error = with_path(row.error(), database_path_);
    note_runtime_error(error);
    return qcore::result<void>::err(error);
  }
  // Success re-arms: a later failure is a new episode.
  last_runtime_error_.reset();
  return qcore::result<void>::ok();
}

void storage_runtime::note_runtime_error(const qcore::error& error) {
  // D-05: the periodic probe can fail repeatedly; the visible
  // note is recorded once per distinct error, not once per poll.
  const bool same_as_last =
      last_runtime_error_.has_value() &&
      last_runtime_error_.value().code == error.code &&
      last_runtime_error_.value().message == error.message;
  last_runtime_error_ = error;
  if (!same_as_last) {
    ++runtime_error_episode_;
    // Runtime errors join the visible degraded state: a storage
    // failure after startup must be as visible as one at open.
    degraded_notes_.push_back("storage runtime error: " + error.message);
  }
}

qcore::error storage_runtime::note_identity_failure(
    const qcore::error& error) {
  const qcore::error stamped = with_path(error, settings_path_);
  last_runtime_error_ = stamped;
  ++runtime_error_episode_;
  degraded_notes_.push_back("host identity secret unavailable (error " +
                            std::to_string(stamped.code) +
                            "): " + stamped.message);
  return stamped;
}

qcore::result<qcore::security::secret_buffer>
storage_runtime::host_identity_secret() {
  using secret_result = qcore::result<qcore::security::secret_buffer>;
  if (closed_) {
    return secret_result::err(note_identity_failure(storage_error(
        storage_errors::kStorageIoFailed,
        "storage_runtime is shut down; host identity secret refused")));
  }
  constexpr std::size_t kIdentitySecretBytes = 32;
  secret_result loaded = settings_.get_secret("host_identity");
  if (loaded.has_value()) {
    if (loaded.value().size() != kIdentitySecretBytes) {
      // A stored identity of the wrong shape is corruption, not
      // a first run: surface it, never regenerate over it.
      return secret_result::err(note_identity_failure(qcore::make_error(
          qcore::security::errors::kSecurityEnvelopeInvalid,
          "host identity secret has an unexpected length",
          "qcore.security")));
    }
    return loaded;
  }
  if (loaded.error().code != storage_errors::kStorageNotFound) {
    // DPAPI/envelope failure (or kUnsupported off Windows): the
    // identity is unavailable. Regenerating would mask tampering
    // or profile corruption, so the failure degrades visibly and
    // the caller falls back with the note in view.
    return secret_result::err(note_identity_failure(loaded.error()));
  }
  // First run: mint 32 bytes from the project's production RNG
  // (CNG BCryptGenRandom via cng_token_source) and persist them
  // as a DPAPI-protected settings field.
#ifdef _WIN32
  qcore::ipc::cng_token_source cng;
  const qcore::result<qcore::ipc::session_token> minted =
      cng.next_token();
  if (!minted.has_value()) {
    return secret_result::err(note_identity_failure(minted.error()));
  }
  secret_result created = qcore::security::secret_buffer::from_bytes(
      std::span<const std::uint8_t>(minted.value()));
  if (!created.has_value()) {
    return secret_result::err(note_identity_failure(created.error()));
  }
  const qcore::result<void> stored =
      settings_.set_secret("host_identity", created.value());
  if (!stored.has_value()) {
    return secret_result::err(note_identity_failure(stored.error()));
  }
  const qcore::result<void> saved = settings_.save();
  if (!saved.has_value()) {
    return secret_result::err(note_identity_failure(saved.error()));
  }
  info_notes_.push_back(
      "host identity secret created and stored (DPAPI-protected)");
  return created;
#else
  return secret_result::err(note_identity_failure(qcore::make_error(
      qcore::errors::kUnsupported,
      "DPAPI is only supported on Windows; the host identity "
      "secret cannot be created on this platform",
      "qcore.security")));
#endif
}

std::optional<qcore::error> storage_runtime::write_meta(
    const std::string& key, const std::string& value) {
  qcore::result<qcore::storage::statement> prepared = database_.prepare(
      "INSERT INTO host_meta(key, value) VALUES(?, ?) ON CONFLICT(key) DO "
      "UPDATE SET value = excluded.value");
  if (!prepared.has_value()) {
    return prepared.error();
  }
  qcore::storage::statement stmt = std::move(prepared).take_value();
  const qcore::result<void> bound_key = stmt.bind_text(1, key);
  if (!bound_key.has_value()) {
    return bound_key.error();
  }
  const qcore::result<void> bound_value = stmt.bind_text(2, value);
  if (!bound_value.has_value()) {
    return bound_value.error();
  }
  const qcore::result<bool> stepped = stmt.step();
  if (!stepped.has_value()) {
    return stepped.error();
  }
  return std::nullopt;
}

qcore::result<void> storage_runtime::record_start() {
  if (closed_) {
    const qcore::error error = with_path(
        storage_error(storage_errors::kStorageIoFailed,
                      "storage_runtime is shut down; record_start refused"),
        database_path_);
    note_runtime_error(error);
    return qcore::result<void>::err(error);
  }
  // Read the current count first (single-threaded runtime; the
  // writes below are one transaction).
  std::int64_t start_count = 0;
  {
    qcore::result<qcore::storage::statement> query = database_.prepare(
        "SELECT value FROM host_meta WHERE key = ?");
    if (!query.has_value()) {
      const qcore::error error = with_path(query.error(), database_path_);
      note_runtime_error(error);
      return qcore::result<void>::err(error);
    }
    qcore::storage::statement stmt = std::move(query).take_value();
    qcore::result<void> bound = stmt.bind_text(1, "start_count");
    if (!bound.has_value()) {
      const qcore::error error = with_path(bound.error(), database_path_);
      note_runtime_error(error);
      return qcore::result<void>::err(error);
    }
    const qcore::result<bool> row = stmt.step();
    if (!row.has_value()) {
      const qcore::error error = with_path(row.error(), database_path_);
      note_runtime_error(error);
      return qcore::result<void>::err(error);
    }
    if (row.value()) {
      const std::string_view text = stmt.column_text(0);
      const auto parsed = std::from_chars(
          text.data(), text.data() + text.size(), start_count);
      if (parsed.ec != std::errc() ||
          parsed.ptr != text.data() + text.size() || start_count < 0) {
        start_count = 0;
        degraded_notes_.push_back(
            "host_meta start_count was unreadable and has been reset");
      }
    }
  }
  qcore::result<qcore::storage::transaction> txn =
      database_.begin_transaction();
  if (!txn.has_value()) {
    const qcore::error error = with_path(txn.error(), database_path_);
    note_runtime_error(error);
    return qcore::result<void>::err(error);
  }
  qcore::storage::transaction active = std::move(txn).take_value();
  std::optional<qcore::error> write_failed =
      write_meta("start_count", std::to_string(start_count + 1));
  if (!write_failed.has_value()) {
    write_failed = write_meta("last_start_utc", utc_now_iso8601());
  }
  if (!write_failed.has_value()) {
    write_failed = write_meta("clean_shutdown", "0");
  }
  if (write_failed.has_value()) {
    const qcore::error error = with_path(*write_failed, database_path_);
    note_runtime_error(error);
    return qcore::result<void>::err(error);  // txn dtor rolls back
  }
  const qcore::result<void> committed = active.commit();
  if (!committed.has_value()) {
    const qcore::error error = with_path(committed.error(), database_path_);
    note_runtime_error(error);
    return qcore::result<void>::err(error);
  }
  return qcore::result<void>::ok();
}

qcore::result<void> storage_runtime::record_clean_shutdown() {
  if (closed_) {
    const qcore::error error = with_path(
        storage_error(
            storage_errors::kStorageIoFailed,
            "storage_runtime is shut down; record_clean_shutdown refused"),
        database_path_);
    note_runtime_error(error);
    return qcore::result<void>::err(error);
  }
  const std::optional<qcore::error> write_failed =
      write_meta("clean_shutdown", "1");
  if (write_failed.has_value()) {
    const qcore::error error = with_path(*write_failed, database_path_);
    note_runtime_error(error);
    return qcore::result<void>::err(error);
  }
  return qcore::result<void>::ok();
}

qcore::result<void> storage_runtime::shutdown() {
  if (closed_) {
    return qcore::result<void>::ok();
  }
  const qcore::result<void> recorded = record_clean_shutdown();
  closed_ = true;
  return recorded;
}

}  // namespace qcore::host
