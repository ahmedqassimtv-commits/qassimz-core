// qcore::host::storage_runtime — the host's storage bring-up owner
// (Phase 06 Step 1).
//
// Opens the Phase 05 storage stack in a fixed order and owns it for
// the process lifetime:
//
//   secure_data_directory(root)          (creates + DACLs the root)
//   instance_lock(root/instance.lock)    (single instance, D3)
//   recovery_journal(root/recovery.journal)
//   settings_store(root/settings.json)
//   persistent_rollback_guard(root/rollback-state.qsec)
//   database(root/qassimz.db) + migrations (journal-wrapped)
//   cache(root/cache)                    (degradable)
//
// The order is load-bearing: the lock must be held before any other
// file is touched (a second instance must never race the first over
// the same state), the journal must exist before the migration it
// wraps, and settings/database open only after both. The cache is
// last because it is the only component whose failure degrades
// instead of refusing startup. The rollback guard opens before the
// database on purpose (Phase 06 Step 3): signature verification
// must never depend on database availability — the guard is an
// independent DPAPI-protected file (Phase 05 decision D7), and a
// corrupt database must not take worker-manifest verification
// down with it. Its open failure is unrecoverable (fail-closed):
// running without rollback state would silently accept rolled-back
// payloads.
//
// Failure classification (Phase 06 order §3.4, binding):
//   * Unrecoverable — open() returns the ORIGINAL storage error
//     (code preserved, path appended to the message): root securing,
//     instance lock (including kStorageAlreadyRunning), journal open
//     (other than the corrupt-quarantine retry below), settings load,
//     rollback guard open, database open, migration/backup. The host
//     must surface the error and exit; it never runs with half a
//     storage stack.
//   * Degraded — open() succeeds, the affected feature is disabled or
//     recovered, and a human-readable note is recorded in state():
//     cache open failure (cache() == nullptr), settings recovered
//     from backup, a torn journal tail, a quarantined corrupt
//     journal (retried once), a recovered interrupted migration, and
//     any other pending journal op (named, left pending — unknown
//     ops are never completed on the caller's behalf).
//
// The host_meta table (migration v1) records start_count,
// last_start_utc, and clean_shutdown so a crash is distinguishable
// from a clean exit on the next start. record_start() is part of
// startup: its failure is a write failure on the authoritative
// database and the host treats it as unrecoverable. Runtime
// record_* failures after startup are surfaced through the return
// value and state().last_runtime_error — never thrown, never
// silently swallowed.
//
// Threading: like qcore::storage::database, a storage_runtime is
// confined to a single thread (the host's UI thread). Not
// thread-safe for concurrent use.
//
// Pure C++20 public header (storage headers only; no Win32 types).
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/result.hpp"
#include "qcore/security/secret_buffer.hpp"
#include "qcore/storage/cache.hpp"
#include "qcore/storage/database.hpp"
#include "qcore/storage/instance_lock.hpp"
#include "qcore/storage/recovery_journal.hpp"
#include "qcore/storage/rollback_store.hpp"
#include "qcore/storage/settings_store.hpp"

// revocation_timestamp_store crosses this header only as a
// reference return and a unique_ptr member, so it is
// forward-declared; the .cpp includes the real header. (The
// rollback_guard type arrives complete via rollback_store.hpp,
// which qcore-storage exposes publicly.)
namespace qcore::security {
class revocation_timestamp_store;
}  // namespace qcore::security

namespace qcore::host {

// The schema version host_migrations() brings a database to, and the
// default of storage_runtime_options::max_schema_version. One number
// for both: the schema the host writes and the schema it will open
// must not be able to drift apart, and they would if each lived in its
// own literal.
inline constexpr std::uint32_t kHostSchemaVersion = 2;

struct storage_runtime_options {
  // Storage root: the application's secured data directory. Every
  // storage file lives directly under it (instance.lock,
  // recovery.journal, settings.json, qassimz.db, cache/) — state is
  // never scattered between the app directory and the data root.
  std::filesystem::path root;
  // Migrations to apply at open, strictly ascending by to_version.
  std::vector<qcore::storage::migration> migrations;
  // Highest schema version this build can open; a newer database is
  // rejected unmodified (kStorageSchemaTooNew). Defaults to
  // kHostSchemaVersion.
  std::uint32_t max_schema_version = kHostSchemaVersion;
  qcore::storage::cache_options cache;
};

// The host's own schema, defined in host_schema.cpp. v1 creates
// host_meta (start bookkeeping); v2 adds recent_projects (the home
// screen's recent-project list). Future host tables land as new
// entries there, never by editing an existing version.
std::vector<qcore::storage::migration> host_migrations();

struct storage_state {
  // True when any degraded note has been recorded.
  bool degraded = false;
  // Human-readable lines naming each affected feature, in the order
  // they were recorded. Shown to the user (bridge event) and logged.
  std::vector<std::string> degraded_notes;
  // Non-degrading facts worth surfacing (e.g. first-run creation
  // of the host identity secret). Logged at startup; they do not
  // mark the runtime degraded.
  std::vector<std::string> info_notes;
  // The most recent runtime (post-open) storage error, if any.
  std::optional<qcore::error> last_runtime_error;
  // D-05: episode number of the current runtime error —
  // incremented each time a NEW error is recorded. A consumer
  // latching "one degradation per episode" keys on this
  // number, so a recovery too fast for its poll to observe
  // still starts a fresh episode.
  std::uint64_t runtime_error_episode = 0;
};

class storage_runtime {
 public:
  // Opens the full stack in the order documented above. On an
  // unrecoverable failure returns the original storage error with
  // the involved path appended to its message and its category
  // classified as "qcore.host.storage" or "qcore.storage" (the
  // route main() uses to show the startup message box — original
  // numeric codes are preserved); nothing is left half-open
  // (already-opened pieces are released in reverse order,
  // including the instance lock).
  static qcore::result<std::unique_ptr<storage_runtime>> open(
      const storage_runtime_options& options);

  storage_runtime(const storage_runtime&) = delete;
  storage_runtime& operator=(const storage_runtime&) = delete;
  storage_runtime(storage_runtime&&) = delete;
  storage_runtime& operator=(storage_runtime&&) = delete;
  // Releases members in reverse open order (cache, database,
  // settings, journal, lock). Does NOT record a clean shutdown —
  // shutdown() is explicit, so destroying without it honestly
  // leaves clean_shutdown=0 for the next start to observe.
  ~storage_runtime();

  storage_state state() const;

  // D-05: periodic post-startup health probe — a real read of
  // the host_meta table. A failure is recorded through the same
  // runtime-error path record_start uses (state().last_runtime_
  // error) and returned; a success clears the recorded error so
  // the host's degradation latch re-arms. Without this producer
  // the storage degradation branch could never fire after
  // startup: the only writers ran during open/record_start.
  qcore::result<void> probe();

  qcore::storage::settings_store& settings() noexcept { return settings_; }
  qcore::storage::database& database() noexcept { return database_; }
  // nullptr when the cache failed to open (degraded mode).
  qcore::storage::cache* cache() noexcept { return cache_.get(); }
  qcore::storage::recovery_journal& journal() noexcept { return journal_; }
  // The persistent rollback guard (Phase 06 Step 3): worker
  // manifest verification commits versions here, so rollback
  // state survives restarts. Always present after a successful
  // open() — its open failure is unrecoverable.
  qcore::security::rollback_guard& rollback_guard() noexcept {
    return *rollback_guard_;
  }
  // Revocation-check timestamp store over the same persistent
  // guard (the D2 offline policy input for Authenticode
  // verification). Recording a check persists through the
  // guard's atomic write; Authenticode treats that record as
  // best-effort bookkeeping. Defined out of line: the store
  // type is forward-declared in this header, and dereferencing
  // the unique_ptr inline would require the complete type in
  // every including TU (MSVC rejects it; MinGW does not).
  qcore::security::revocation_timestamp_store& revocation_store() noexcept;

  // The host identity secret: 32 random bytes stored as a
  // DPAPI-protected settings field ("host_identity"), created
  // on first use (CNG random, the project's production RNG) and
  // loaded afterwards. The host derives the worker pipe name
  // from it. Failure policy: an envelope/DPAPI failure is
  // degraded and returned as err with a visible note — the
  // secret is NEVER silently regenerated, because regeneration
  // would mask tampering or profile corruption. Off Windows
  // (DPAPI unavailable) it fails with kUnsupported and the
  // same visible note. Creation records an info note.
  qcore::result<qcore::security::secret_buffer> host_identity_secret();

  // True when the previous run recorded a clean shutdown (or when
  // there was no previous run). Read at open, before record_start()
  // overwrites the flag.
  bool previous_shutdown_was_clean() const noexcept {
    return previous_clean_shutdown_;
  }

  // Records this start: start_count + 1, last_start_utc = now
  // (ISO-8601 UTC), clean_shutdown = 0 — one transaction. A failure
  // is recorded in state().last_runtime_error and returned.
  qcore::result<void> record_start();
  // Records clean_shutdown = 1. Same error surfacing.
  qcore::result<void> record_clean_shutdown();

  // Records the clean shutdown and closes the runtime to further
  // record_* calls (they fail with kStorageIoFailed afterwards
  // instead of writing through a closing stack). Idempotent: a
  // second shutdown() returns ok without rewriting. Members are
  // released by the destructor, in reverse open order.
  qcore::result<void> shutdown();

 private:
  storage_runtime(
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
      std::vector<std::string> degraded_notes);

  // Upserts one host_meta row inside the caller's transaction.
  // Returns the error on failure, std::nullopt on success.
  std::optional<qcore::error> write_meta(const std::string& key,
                                         const std::string& value);
  void note_runtime_error(const qcore::error& error);
  // Records a degraded identity-secret failure (note with the
  // error code + last_runtime_error) and returns the stamped
  // error for the caller to propagate.
  qcore::error note_identity_failure(const qcore::error& error);

  // Declaration order = open order; destruction is the exact
  // reverse (cache first, instance lock last). The revocation
  // adapter points at the guard, so it is declared after it and
  // destructs before it.
  qcore::storage::instance_lock lock_;
  qcore::storage::recovery_journal journal_;
  qcore::storage::settings_store settings_;
  std::unique_ptr<qcore::storage::persistent_rollback_guard>
      rollback_guard_;
  std::unique_ptr<qcore::security::revocation_timestamp_store>
      revocation_store_;
  qcore::storage::database database_;
  std::unique_ptr<qcore::storage::cache> cache_;

  // Kept so record_* failures can name the database file they
  // failed on (and carry the storage category) when main() surfaces
  // them through host::create. settings_path_ serves the same
  // purpose for identity-secret failures.
  std::filesystem::path database_path_;
  std::filesystem::path settings_path_;
  bool previous_clean_shutdown_ = true;
  bool closed_ = false;
  std::vector<std::string> degraded_notes_;
  std::vector<std::string> info_notes_;
  std::optional<qcore::error> last_runtime_error_;
  // D-05: see storage_state::runtime_error_episode.
  std::uint64_t runtime_error_episode_ = 0;
};

}  // namespace qcore::host
