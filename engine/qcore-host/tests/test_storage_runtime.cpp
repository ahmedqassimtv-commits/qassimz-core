// Storage runtime tests (Phase 06 Step 1): the host's storage
// bring-up must fail closed with the original error on
// unrecoverable failures, degrade visibly on recoverable ones, and
// never run with half a storage stack. Every test names the
// failure it catches.
//
// These tests run on Windows CI (qcore-host is WIN32-gated) and
// are also compiled standalone on Linux during development. They
// never rely on permission bits (CI/sandbox may run as root):
// unusable paths are built from regular files used as parents or
// as directories.
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "qcore/error.hpp"
#include "qcore/host/storage_runtime.hpp"
#include "qcore/json/json.hpp"
#include "qcore/security/authenticode.hpp"
#include "qcore/security/crypto.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/storage/errors.hpp"
#include "qcore/storage/instance_lock.hpp"
#include "qcore/storage/recovery_journal.hpp"
#include "signature_test_seam.hpp"
#include "worker_manifest.hpp"

#ifdef _WIN32
#include "qcore/host/host.hpp"
#endif

namespace {

using qcore::host::host_migrations;
using qcore::host::kHostSchemaVersion;
using qcore::host::storage_runtime;
using qcore::host::storage_runtime_options;
namespace errors = qcore::storage::errors;

std::string pid_text() {
#ifdef _WIN32
  return std::to_string(static_cast<unsigned long>(::GetCurrentProcessId()));
#else
  return std::to_string(static_cast<long long>(::getpid()));
#endif
}

void write_file(const std::filesystem::path& path, const std::string& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << bytes;
}

std::string read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in),
          std::istreambuf_iterator<char>()};
}

bool notes_contain(const std::vector<std::string>& notes,
                   const std::string& needle) {
  for (const std::string& note : notes) {
    if (note.find(needle) != std::string::npos) {
      return true;
    }
  }
  return false;
}

class StorageRuntimeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const std::string test_name =
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    root_ = std::filesystem::temp_directory_path() /
            ("qassimz-sr-" + test_name + "-" + pid_text());
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
    std::filesystem::create_directories(root_);
  }
  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  qcore::result<std::unique_ptr<storage_runtime>> open_runtime(
      const std::vector<qcore::storage::migration>& migrations,
      std::uint32_t max_version) {
    storage_runtime_options options;
    options.root = root_;
    options.migrations = migrations;
    options.max_schema_version = max_version;
    return storage_runtime::open(options);
  }

  std::unique_ptr<storage_runtime> open_default() {
    auto opened = open_runtime(host_migrations(), kHostSchemaVersion);
    EXPECT_TRUE(opened.has_value()) << opened.error().to_string();
    return std::move(opened).take_value();
  }

  std::filesystem::path root_;
};

// Catches: a corrupt database being silently reinitialized (or the
// host starting on top of it). Open must refuse, the corrupt bytes
// must be untouched, and no settings file may be created on the
// way to the failure.
TEST_F(StorageRuntimeTest, CorruptDatabaseFailsClosedAndWritesNothing) {
  const std::string garbage = "this is not a sqlite database";
  write_file(root_ / "qassimz.db", garbage);

  auto opened = open_runtime(host_migrations(), kHostSchemaVersion);
  ASSERT_FALSE(opened.has_value());
  EXPECT_TRUE(opened.error().code == errors::kStorageCorruptionDetected ||
              opened.error().code == errors::kStorageDatabaseError)
      << opened.error().to_string();
  // The category is the route to main()'s startup message box:
  // every storage bring-up failure must carry a storage category.
  EXPECT_TRUE(opened.error().category == "qcore.host.storage" ||
              opened.error().category == "qcore.storage")
      << opened.error().to_string();
  EXPECT_EQ(read_file(root_ / "qassimz.db"), garbage);
  EXPECT_FALSE(std::filesystem::exists(root_ / "settings.json"));
}

// Catches: an unusable storage root producing a bare error code
// with no path, or a partial stack. The failure must name the
// path it could not use, and carry a storage category so main()
// routes it to the startup message box instead of a silent exit.
TEST_F(StorageRuntimeTest, UnusableRootFailsWithPath) {
  const std::filesystem::path blocker = root_ / "blocker";
  write_file(blocker, "regular file, not a directory");
  storage_runtime_options options;
  options.root = blocker / "data";
  options.migrations = host_migrations();
  options.max_schema_version = kHostSchemaVersion;

  auto opened = storage_runtime::open(options);
  ASSERT_FALSE(opened.has_value());
  EXPECT_NE(opened.error().message.find(options.root.string()),
            std::string::npos)
      << opened.error().to_string();
  EXPECT_TRUE(opened.error().category == "qcore.host.storage" ||
              opened.error().category == "qcore.storage")
      << opened.error().to_string();
}

// Catches: two runtimes (or a runtime and a foreign holder)
// opening the same state concurrently. The lock holder wins; the
// runtime refuses with kStorageAlreadyRunning. The holder here is
// in-process; the real two-process variant belongs with Step 2's
// supervision work, where a second process exists to test against.
TEST_F(StorageRuntimeTest, LockedByAnotherProcessFails) {
  auto held = qcore::storage::instance_lock::acquire(root_ / "instance.lock");
  ASSERT_TRUE(held.has_value()) << held.error().to_string();

  auto opened = open_runtime(host_migrations(), kHostSchemaVersion);
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code, errors::kStorageAlreadyRunning);
  EXPECT_TRUE(opened.error().category == "qcore.host.storage" ||
              opened.error().category == "qcore.storage")
      << opened.error().to_string();
}

// Catches: a failed migration leaving the database half-migrated
// or the app continuing on a broken schema. The migration must
// roll back, open must refuse, and the previous version + data
// must survive for the next attempt.
TEST_F(StorageRuntimeTest, MigrationFailureRollsBackAndRefuses) {
  {
    auto runtime = open_default();
    ASSERT_TRUE(runtime != nullptr);
    auto prepared = runtime->database().prepare(
        "INSERT INTO host_meta(key, value) VALUES(?, ?)");
    ASSERT_TRUE(prepared.has_value()) << prepared.error().to_string();
    auto stmt = std::move(prepared).take_value();
    ASSERT_TRUE(stmt.bind_text(1, "probe").has_value());
    ASSERT_TRUE(stmt.bind_text(2, "alive").has_value());
    ASSERT_TRUE(stmt.step().has_value());
    ASSERT_TRUE(runtime->shutdown().has_value());
  }

  std::vector<qcore::storage::migration> with_bad_next = host_migrations();
  with_bad_next.push_back(qcore::storage::migration{
      kHostSchemaVersion + 1, {"THIS IS NOT VALID SQL"}});
  auto refused = open_runtime(with_bad_next, kHostSchemaVersion + 1);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, errors::kStorageMigrationFailed);

  auto runtime = open_runtime(host_migrations(), kHostSchemaVersion);
  ASSERT_TRUE(runtime.has_value()) << runtime.error().to_string();
  auto reopened = std::move(runtime).take_value();
  EXPECT_EQ(reopened->database().schema_version(), kHostSchemaVersion);
  auto query = reopened->database().prepare(
      "SELECT value FROM host_meta WHERE key = ?");
  ASSERT_TRUE(query.has_value()) << query.error().to_string();
  auto stmt = std::move(query).take_value();
  ASSERT_TRUE(stmt.bind_text(1, "probe").has_value());
  auto row = stmt.step();
  ASSERT_TRUE(row.has_value() && row.value());
  EXPECT_EQ(stmt.column_text(0), "alive");
  // The failed attempt left a pending db.migrate record; this open
  // recovered it instead of pretending the journal was clean.
  EXPECT_TRUE(notes_contain(reopened->state().degraded_notes, "migration"));
}

// Catches: the v1 -> v2 upgrade being a reset, losing the start
// bookkeeping a v1 install already has, or re-running on every start.
// A v1 database opens at v1, the next start migrates it in place, and a
// third start is a no-op at v2.
TEST_F(StorageRuntimeTest, MigrationFromVersionOneUpgradesInPlace) {
  // Build a database exactly as a v1 install left it: the v1 step alone.
  {
    const std::vector<qcore::storage::migration> all = host_migrations();
    ASSERT_FALSE(all.empty());
    const std::vector<qcore::storage::migration> v1_only{all.front()};
    auto opened = open_runtime(v1_only, 1);
    ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
    auto runtime = std::move(opened).take_value();
    EXPECT_EQ(runtime->database().schema_version(), 1u);
    ASSERT_TRUE(runtime->record_start().has_value());
    ASSERT_TRUE(runtime->shutdown().has_value());
  }
  // The next start migrates it forward, and host_meta keeps its data.
  {
    auto opened = open_runtime(host_migrations(), kHostSchemaVersion);
    ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
    auto runtime = std::move(opened).take_value();
    EXPECT_EQ(runtime->database().schema_version(), kHostSchemaVersion);
    auto query = runtime->database().prepare(
        "SELECT value FROM host_meta WHERE key = ?");
    ASSERT_TRUE(query.has_value()) << query.error().to_string();
    auto stmt = std::move(query).take_value();
    ASSERT_TRUE(stmt.bind_text(1, "start_count").has_value());
    const auto row = stmt.step();
    ASSERT_TRUE(row.has_value() && row.value());
    EXPECT_EQ(stmt.column_text(0), "1");
    auto table =
        runtime->database().prepare("SELECT COUNT(*) FROM recent_projects");
    ASSERT_TRUE(table.has_value()) << table.error().to_string();
    auto count = std::move(table).take_value();
    const auto counted = count.step();
    ASSERT_TRUE(counted.has_value() && counted.value());
    EXPECT_EQ(count.column_int64(0), 0);
    ASSERT_TRUE(runtime->shutdown().has_value());
  }
  // A third start is a no-op: still v2, and no migration was reported.
  {
    auto opened = open_runtime(host_migrations(), kHostSchemaVersion);
    ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
    auto runtime = std::move(opened).take_value();
    EXPECT_EQ(runtime->database().schema_version(), kHostSchemaVersion);
    EXPECT_FALSE(notes_contain(runtime->state().degraded_notes, "migration"));
  }
}

// Catches: a second instance double-opening live state. The
// second open refuses; the first runtime is undisturbed and still
// records its clean shutdown.
TEST_F(StorageRuntimeTest, SecondInstanceNoDoubleOpen) {
  auto first = open_default();
  ASSERT_TRUE(first != nullptr);

  auto second = open_runtime(host_migrations(), kHostSchemaVersion);
  ASSERT_FALSE(second.has_value());
  EXPECT_EQ(second.error().code, errors::kStorageAlreadyRunning);

  EXPECT_TRUE(first->record_start().has_value());
  EXPECT_TRUE(first->shutdown().has_value());
}

// Catches: a cache failure taking the whole startup down (or
// being silently ignored). The cache is disposable: open must
// succeed degraded, cache() must be null, and settings + database
// must stay fully usable.
TEST_F(StorageRuntimeTest, CacheFailureDegradesNotFails) {
  write_file(root_ / "cache", "regular file where the cache dir belongs");

  auto runtime = open_default();
  ASSERT_TRUE(runtime != nullptr);
  EXPECT_EQ(runtime->cache(), nullptr);
  EXPECT_TRUE(runtime->state().degraded);
  EXPECT_TRUE(notes_contain(runtime->state().degraded_notes, "cache"));
  EXPECT_TRUE(runtime->record_start().has_value());
  EXPECT_TRUE(runtime->settings().set_string("probe", "ok").has_value());
}

// Catches: settings corruption being silently reset to defaults.
// The backup recovery must engage, be reported as degraded, and
// serve the backup's values.
TEST_F(StorageRuntimeTest, SettingsRecoveredFromBackupDegrades) {
  {
    auto runtime = open_default();
    ASSERT_TRUE(runtime != nullptr);
    ASSERT_TRUE(runtime->settings().set_string("k", "v1").has_value());
    ASSERT_TRUE(runtime->settings().save().has_value());
    ASSERT_TRUE(runtime->settings().set_string("k", "v2").has_value());
    ASSERT_TRUE(runtime->settings().save().has_value());
    ASSERT_TRUE(runtime->shutdown().has_value());
  }
  write_file(root_ / "settings.json", "{ corrupt");

  auto runtime = open_default();
  ASSERT_TRUE(runtime != nullptr);
  EXPECT_TRUE(runtime->state().degraded);
  EXPECT_TRUE(notes_contain(runtime->state().degraded_notes, "backup"));
  EXPECT_EQ(runtime->settings().find_string("k").value_or("<absent>"), "v1");
}

// Catches: an interrupted migration (crash between journal begin
// and complete) being forgotten. The next open must recover the
// record — complete it after the transactional migration completed
// — and say so.
TEST_F(StorageRuntimeTest, JournalPendingMigrationRecovered) {
  {
    auto journal =
        qcore::storage::recovery_journal::open(root_ / "recovery.journal");
    ASSERT_TRUE(journal.has_value()) << journal.error().to_string();
    auto opened = std::move(journal).take_value();
    ASSERT_TRUE(opened.begin("db.migrate", "from=0 to=1").has_value());
  }  // destroyed without complete(): the interrupted-migration shape

  auto runtime = open_default();
  ASSERT_TRUE(runtime != nullptr);
  EXPECT_TRUE(runtime->state().degraded);
  EXPECT_TRUE(notes_contain(runtime->state().degraded_notes,
                            "interrupted database migration"));
  for (const auto& op : runtime->journal().pending()) {
    EXPECT_NE(op.op, "db.migrate");
  }
}

// Catches: a corrupt journal either wedging startup forever or
// being silently discarded. The quarantine + single retry must
// recover with a visible note.
TEST_F(StorageRuntimeTest, JournalCorruptQuarantineRecovers) {
  write_file(root_ / "recovery.journal", "v2|B|op|detail|00000000\n");

  auto runtime = open_default();
  ASSERT_TRUE(runtime != nullptr);
  EXPECT_TRUE(runtime->state().degraded);
  EXPECT_TRUE(notes_contain(runtime->state().degraded_notes, "quarantined"));
}

// Catches: a runtime storage error crashing the host or vanishing
// silently. After shutdown, record_* must refuse with an error
// that state() exposes — no crash, no silent write.
TEST_F(StorageRuntimeTest, RuntimeStorageErrorSurfacesNotCrashes) {
  auto runtime = open_default();
  ASSERT_TRUE(runtime != nullptr);
  ASSERT_TRUE(runtime->record_start().has_value());
  ASSERT_TRUE(runtime->shutdown().has_value());

  const auto refused = runtime->record_start();
  EXPECT_FALSE(refused.has_value());
  EXPECT_TRUE(runtime->state().last_runtime_error.has_value());
  // Order 22 Part A: a runtime error is reported through
  // last_runtime_error/episode only; degraded_notes_ is the
  // open-time list, so a runtime refusal does not set degraded.
  EXPECT_FALSE(runtime->state().degraded);
  EXPECT_EQ(runtime->state().runtime_error_episode, 1u);
  EXPECT_FALSE(runtime->record_clean_shutdown().has_value());
  // shutdown() is idempotent even after the refusals above.
  EXPECT_TRUE(runtime->shutdown().has_value());
}

// Order 22 Part A (F1): a transient probe failure is reported
// through last_runtime_error/episode and clears on recovery; it
// must not mark the runtime degraded for the rest of the session
// (degraded_notes_ is the open-time-only list). The failure is
// real: host_meta is dropped under the live runtime, then
// recreated so the next probe succeeds; a second, distinct
// failure (wrong schema) starts a new episode.
TEST_F(StorageRuntimeTest, RuntimeErrorIsReportedAndClearsOnRecovery) {
  auto runtime = open_default();
  ASSERT_TRUE(runtime != nullptr);
  ASSERT_TRUE(runtime->record_start().has_value());
  ASSERT_TRUE(runtime->probe().has_value());

  ASSERT_TRUE(runtime->database().exec("DROP TABLE host_meta").has_value());
  EXPECT_FALSE(runtime->probe().has_value());
  EXPECT_FALSE(runtime->state().degraded);
  EXPECT_TRUE(runtime->state().last_runtime_error.has_value());
  EXPECT_EQ(runtime->state().runtime_error_episode, 1u);

  ASSERT_TRUE(runtime->database()
                  .exec("CREATE TABLE host_meta (key TEXT PRIMARY KEY, "
                        "value TEXT NOT NULL)")
                  .has_value());
  EXPECT_TRUE(runtime->probe().has_value());
  EXPECT_FALSE(runtime->state().last_runtime_error.has_value());
  EXPECT_FALSE(runtime->state().degraded);
  EXPECT_EQ(runtime->state().runtime_error_episode, 1u);

  ASSERT_TRUE(runtime->database().exec("DROP TABLE host_meta").has_value());
  ASSERT_TRUE(runtime->database()
                  .exec("CREATE TABLE host_meta (k TEXT)")
                  .has_value());
  EXPECT_FALSE(runtime->probe().has_value());
  EXPECT_TRUE(runtime->state().last_runtime_error.has_value());
  EXPECT_FALSE(runtime->state().degraded);
  EXPECT_EQ(runtime->state().runtime_error_episode, 2u);

  ASSERT_TRUE(runtime->database().exec("DROP TABLE host_meta").has_value());
  ASSERT_TRUE(runtime->database()
                  .exec("CREATE TABLE host_meta (key TEXT PRIMARY KEY, "
                        "value TEXT NOT NULL)")
                  .has_value());
  EXPECT_TRUE(runtime->shutdown().has_value());
}

// Catches: the clean-shutdown flag lying — a crash looking clean
// or a clean exit looking like a crash. The flag must round-trip
// through shutdown() and stay 0 when the runtime dies without it.
TEST_F(StorageRuntimeTest, PreviousCleanShutdownFlag) {
  {
    auto runtime = open_default();
    ASSERT_TRUE(runtime != nullptr);
    EXPECT_TRUE(runtime->previous_shutdown_was_clean());  // first run
    ASSERT_TRUE(runtime->record_start().has_value());
    ASSERT_TRUE(runtime->shutdown().has_value());
  }
  {
    auto runtime = open_default();
    ASSERT_TRUE(runtime != nullptr);
    EXPECT_TRUE(runtime->previous_shutdown_was_clean());
    ASSERT_TRUE(runtime->record_start().has_value());
    // No shutdown(): destruction simulates a crash.
  }
  {
    auto runtime = open_default();
    ASSERT_TRUE(runtime != nullptr);
    EXPECT_FALSE(runtime->previous_shutdown_was_clean());
  }
}

// Catches: start bookkeeping drifting — start_count must
// increment per recorded start and last_start_utc must be an
// ISO-8601 UTC stamp.
TEST_F(StorageRuntimeTest, StartCountAndTimestampRecorded) {
  auto runtime = open_default();
  ASSERT_TRUE(runtime != nullptr);
  ASSERT_TRUE(runtime->record_start().has_value());

  auto read_meta = [&runtime](const std::string& key) {
    auto query = runtime->database().prepare(
        "SELECT value FROM host_meta WHERE key = ?");
    EXPECT_TRUE(query.has_value()) << query.error().to_string();
    auto stmt = std::move(query).take_value();
    EXPECT_TRUE(stmt.bind_text(1, key).has_value());
    auto row = stmt.step();
    EXPECT_TRUE(row.has_value() && row.value());
    return std::string(stmt.column_text(0));
  };
  EXPECT_EQ(read_meta("start_count"), "1");
  const std::string stamp = read_meta("last_start_utc");
  EXPECT_EQ(stamp.size(), 20u);
  EXPECT_EQ(stamp[10], 'T');
  EXPECT_EQ(stamp.back(), 'Z');
  EXPECT_EQ(read_meta("clean_shutdown"), "0");

  ASSERT_TRUE(runtime->shutdown().has_value());
  EXPECT_EQ(read_meta("clean_shutdown"), "1");
}

#ifdef _WIN32
// Catches: host::create swallowing a storage failure or mapping
// it to a generic error. A corrupt database under storage_root
// must fail create() with the storage error itself, before any
// window exists.
TEST_F(StorageRuntimeTest, HostCreateWithCorruptStorageFails) {
  write_file(root_ / "qassimz.db", "this is not a sqlite database");
  qcore::host::host_options options;
  options.app_id = "QASSIMZ.Test";
  options.storage_root = root_;

  auto created = qcore::host::host::create(options);
  ASSERT_FALSE(created.has_value());
  EXPECT_TRUE(created.error().code == errors::kStorageCorruptionDetected ||
              created.error().code == errors::kStorageDatabaseError)
      << created.error().to_string();
}
#endif

// ---- Phase 06 Step 3: storage meets security -------------------

namespace security_errors = qcore::security::errors;
namespace host_detail = qcore::host::detail;

std::string digest_hex(const qcore::security::sha256_digest& digest) {
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string out;
  out.resize(digest.size() * 2U);
  for (std::size_t i = 0; i < digest.size(); ++i) {
    const unsigned byte = static_cast<unsigned>(digest[i]);
    out[2U * i] = kDigits[(byte >> 4U) & 0x0FU];
    out[2U * i + 1U] = kDigits[byte & 0x0FU];
  }
  return out;
}

std::vector<std::uint8_t> signed_manifest(
    const qcore::security::testing::test_keypair& keys,
    std::uint64_t version, std::span<const std::uint8_t> exe_bytes,
    std::vector<std::uint8_t>& manifest_out) {
  const auto digest = qcore::security::sha256(exe_bytes);
  const std::string text =
      qcore::json::value::object(
          {{"version", qcore::json::value::unsigned_integer(version)},
           {"sha256",
            qcore::json::value::string(digest_hex(digest.value()))}})
          .to_string();
  manifest_out.assign(text.begin(), text.end());
  const auto sig = qcore::security::testing::sign_test_payload(
      keys, host_detail::kWorkerManifestPayloadType, version,
      manifest_out);
  const qcore::security::ed25519_signature bytes = sig.value();
  return std::vector<std::uint8_t>(bytes.begin(), bytes.end());
}

host_detail::manifest_verifier_fn runtime_test_verifier(
    const qcore::security::testing::test_keypair& keys,
    qcore::security::rollback_guard& guard) {
  return [&keys, &guard](
             const qcore::security::signed_payload_request& request) {
    host_detail::launch_rollback_guard launch_guard(guard);
    return qcore::security::testing::verify_and_commit_with_test_key(
        request, keys.public_key, launch_guard,
        [] { return qcore::result<void>::ok(); });
  };
}

constexpr std::array<std::uint8_t, 5> kWorkerBytes{0x4DU, 0x5AU, 0x01U,
                                                   0x02U, 0x03U};

// Catches: the runtime opening without its rollback guard (or
// the revocation store silently inventing a timestamp). A
// fresh root reports no versions seen and no revocation check
// recorded — the D2 policy's fail-closed inputs.
TEST_F(StorageRuntimeTest, RollbackGuardOpensWithRuntime) {
  auto runtime = open_default();
  ASSERT_NE(runtime, nullptr);
  EXPECT_EQ(runtime->rollback_guard()
                .highest_seen(host_detail::kWorkerManifestPayloadType)
                .value(),
            0U);
  const auto last =
      runtime->revocation_store()
          .last_successful_revocation_check_utc();
  ASSERT_TRUE(last.has_value()) << last.error().to_string();
  EXPECT_FALSE(last.value().has_value());
#ifdef _WIN32
  ASSERT_TRUE(runtime->revocation_store()
                  .record_successful_revocation_check_utc(1700000000)
                  .has_value());
  const auto outer =
      runtime->revocation_store().last_successful_revocation_check_utc();
  ASSERT_TRUE(outer.has_value()) << outer.error().to_string();
  const auto inner = outer.value();
  if (!inner.has_value()) {
    FAIL() << "no last-successful revocation timestamp";
  }
  EXPECT_EQ(inner.value(), 1700000000);
#else
  // DPAPI persistence is Windows-only: the record failure must
  // surface as an error, never a silent success.
  EXPECT_FALSE(runtime->revocation_store()
                   .record_successful_revocation_check_utc(1700000000)
                   .has_value());
#endif
}

// Catches: a DPAPI/envelope failure on the host identity secret
// being silently regenerated over (masking tampering) or
// swallowed. The failure must surface as an error plus a
// visible degraded note naming the identity secret, and the
// stored bytes must stay untouched.
TEST_F(StorageRuntimeTest, DpapiFailureSurfaces) {
#ifdef _WIN32
  {
    auto runtime = open_default();
    ASSERT_NE(runtime, nullptr);
    auto identity = runtime->host_identity_secret();
    ASSERT_TRUE(identity.has_value()) << identity.error().to_string();
    EXPECT_EQ(identity.value().size(), 32U);
    EXPECT_TRUE(notes_contain(runtime->state().info_notes,
                              "host identity secret created"));
    ASSERT_TRUE(runtime->shutdown().has_value());
  }
  // Corrupt the DPAPI envelope hex in place, keeping valid
  // JSON and valid hex: the settings load succeeds, the
  // unprotect must fail. The flip targets the last hex digit:
  // the final byte of the trailing DPAPI HMAC signature, the
  // region Windows authenticates. (Flipping a header byte —
  // version, GUIDs, flags — leaves the unprotect succeeding:
  // run #174 proved that the hard way.)
  std::string settings_text = read_file(root_ / "settings.json");
  const std::size_t qsec = settings_text.find("$qsec");
  ASSERT_NE(qsec, std::string::npos) << settings_text;
  const std::size_t hex_open = settings_text.find('"', qsec + 6U);
  ASSERT_NE(hex_open, std::string::npos);
  const std::size_t hex_close = settings_text.find('"', hex_open + 1U);
  ASSERT_NE(hex_close, std::string::npos);
  ASSERT_GT(hex_close, hex_open + 1U);
  const std::size_t flip = hex_close - 1U;
  settings_text[flip] = settings_text[flip] == '0' ? '1' : '0';
  write_file(root_ / "settings.json", settings_text);
  const std::string corrupted = read_file(root_ / "settings.json");

  auto runtime = open_default();
  ASSERT_NE(runtime, nullptr);
  auto identity = runtime->host_identity_secret();
  ASSERT_FALSE(identity.has_value())
      << "a corrupt identity envelope must not regenerate";
  EXPECT_EQ(identity.error().code, security_errors::kSecurityDpapiFailed)
      << identity.error().to_string();
  EXPECT_TRUE(runtime->state().degraded);
  EXPECT_TRUE(notes_contain(runtime->state().degraded_notes,
                            "host identity secret unavailable"));
  EXPECT_EQ(read_file(root_ / "settings.json"), corrupted)
      << "the corrupt envelope must be left untouched";
#else
  auto runtime = open_default();
  ASSERT_NE(runtime, nullptr);
  auto identity = runtime->host_identity_secret();
  ASSERT_FALSE(identity.has_value());
  EXPECT_EQ(identity.error().code, qcore::errors::kUnsupported);
  EXPECT_TRUE(runtime->state().degraded);
  EXPECT_TRUE(notes_contain(runtime->state().degraded_notes,
                            "host identity secret unavailable"));
#endif
}

#ifdef _WIN32
// Catches: rollback state living only in memory — a committed
// worker manifest version must survive a runtime restart
// (guard state file on disk, highest_seen preserved).
TEST_F(StorageRuntimeTest, GuardStateSurvivesRestart) {
  qcore::security::testing::test_keypair keys;
  ASSERT_TRUE(qcore::security::testing::generate_test_keypair(keys));
  {
    auto runtime = open_default();
    ASSERT_NE(runtime, nullptr);
    std::vector<std::uint8_t> manifest;
    const auto sig = signed_manifest(keys, 3, kWorkerBytes, manifest);
    const auto verified = host_detail::verify_worker_manifest(
        host_detail::worker_manifest_inputs{manifest, sig, kWorkerBytes},
        runtime_test_verifier(keys, runtime->rollback_guard()));
    ASSERT_TRUE(verified.has_value()) << verified.error().to_string();
    EXPECT_TRUE(std::filesystem::exists(root_ / "rollback-state.qsec"));
    ASSERT_TRUE(runtime->shutdown().has_value());
  }
  auto reopened = open_default();
  ASSERT_NE(reopened, nullptr);
  EXPECT_EQ(reopened->rollback_guard()
                .highest_seen(host_detail::kWorkerManifestPayloadType)
                .value(),
            3U);
}

// Catches: a downgraded worker manifest being accepted after a
// restart because the guard forgot version 2 — the persistent
// guard must reject version 1 while still accepting version 2
// (the installed version relaunches).
TEST_F(StorageRuntimeTest, RolledBackWorkerVersionRejected) {
  qcore::security::testing::test_keypair keys;
  ASSERT_TRUE(qcore::security::testing::generate_test_keypair(keys));
  {
    auto runtime = open_default();
    ASSERT_NE(runtime, nullptr);
    std::vector<std::uint8_t> manifest_v2;
    const auto sig_v2 =
        signed_manifest(keys, 2, kWorkerBytes, manifest_v2);
    ASSERT_TRUE(host_detail::verify_worker_manifest(
        host_detail::worker_manifest_inputs{manifest_v2, sig_v2, kWorkerBytes},
                    runtime_test_verifier(keys,
                                          runtime->rollback_guard()))
                    .has_value());
    ASSERT_TRUE(runtime->shutdown().has_value());
  }
  auto reopened = open_default();
  ASSERT_NE(reopened, nullptr);
  std::vector<std::uint8_t> manifest_v1;
  const auto sig_v1 = signed_manifest(keys, 1, kWorkerBytes, manifest_v1);
  const auto rolled_back = host_detail::verify_worker_manifest(
        host_detail::worker_manifest_inputs{manifest_v1, sig_v1, kWorkerBytes},
      runtime_test_verifier(keys, reopened->rollback_guard()));
  ASSERT_FALSE(rolled_back.has_value());
  EXPECT_EQ(rolled_back.error().code,
            security_errors::kSecurityRollbackRejected);

  std::vector<std::uint8_t> manifest_v2;
  const auto sig_v2 = signed_manifest(keys, 2, kWorkerBytes, manifest_v2);
  EXPECT_TRUE(host_detail::verify_worker_manifest(
        host_detail::worker_manifest_inputs{manifest_v2, sig_v2, kWorkerBytes},
                  runtime_test_verifier(keys,
                                        reopened->rollback_guard()))
                  .has_value())
      << "the installed version must still verify after restart";
}
#endif  // _WIN32

}  // namespace
