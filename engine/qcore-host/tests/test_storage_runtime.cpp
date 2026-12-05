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
#include "qcore/storage/errors.hpp"
#include "qcore/storage/instance_lock.hpp"
#include "qcore/storage/recovery_journal.hpp"

#ifdef _WIN32
#include "qcore/host/host.hpp"
#endif

namespace {

using qcore::host::host_migrations;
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
    auto opened = open_runtime(host_migrations(), 1);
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

  auto opened = open_runtime(host_migrations(), 1);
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
  options.max_schema_version = 1;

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

  auto opened = open_runtime(host_migrations(), 1);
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

  std::vector<qcore::storage::migration> with_bad_v2 = host_migrations();
  with_bad_v2.push_back(
      qcore::storage::migration{2, {"THIS IS NOT VALID SQL"}});
  auto refused = open_runtime(with_bad_v2, 2);
  ASSERT_FALSE(refused.has_value());
  EXPECT_EQ(refused.error().code, errors::kStorageMigrationFailed);

  auto runtime = open_runtime(host_migrations(), 2);
  ASSERT_TRUE(runtime.has_value()) << runtime.error().to_string();
  auto reopened = std::move(runtime).take_value();
  EXPECT_EQ(reopened->database().schema_version(), 1u);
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

// Catches: a second instance double-opening live state. The
// second open refuses; the first runtime is undisturbed and still
// records its clean shutdown.
TEST_F(StorageRuntimeTest, SecondInstanceNoDoubleOpen) {
  auto first = open_default();
  ASSERT_TRUE(first != nullptr);

  auto second = open_runtime(host_migrations(), 1);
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
  EXPECT_TRUE(runtime->state().degraded);
  EXPECT_FALSE(runtime->record_clean_shutdown().has_value());
  // shutdown() is idempotent even after the refusals above.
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

}  // namespace
