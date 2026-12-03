// Database tests (Phase 05 PR 4): pragma verification, prepared-only
// access, RAII transactions, corruption fail-closed, transactional
// migrations with verified backups, Arabic paths end-to-end.
#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/storage/database.hpp"
#include "qcore/storage/errors.hpp"

namespace {

using qcore::storage::database;
using qcore::storage::migration;
namespace errors = qcore::storage::errors;

class DatabaseTest : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = std::filesystem::temp_directory_path() /
           ("qassimz-db-" +
            std::to_string(::testing::UnitTest::GetInstance()
                               ->current_test_info()
                               ->line()));
    std::filesystem::create_directories(dir_);
    path_ = dir_ / "app.db";
  }
  void TearDown() override { std::filesystem::remove_all(dir_); }

  database open_db(std::uint32_t max_version = 3) {
    auto opened = database::open(path_, max_version);
    EXPECT_TRUE(opened.has_value()) << opened.error().to_string();
    return std::move(opened).take_value();
  }

  std::vector<std::filesystem::path> backup_files() {
    std::vector<std::filesystem::path> found;
    for (const auto& entry : std::filesystem::directory_iterator(dir_)) {
      const std::string name = entry.path().filename().string();
      if (name.find(".pre-migration-") != std::string::npos &&
          name.ends_with(".bak")) {
        found.push_back(entry.path());
      }
    }
    return found;
  }

  std::vector<std::uint8_t> read_bytes(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {(std::istreambuf_iterator<char>(input)),
            std::istreambuf_iterator<char>()};
  }

  std::int64_t count_rows(database& db, const char* table) {
    auto stmt = db.prepare(std::string("SELECT COUNT(*) FROM ") + table);
    EXPECT_TRUE(stmt.has_value()) << stmt.error().to_string();
    auto prepared = std::move(stmt).take_value();
    auto row = prepared.step();
    EXPECT_TRUE(row.has_value() && row.value());
    return prepared.column_int64(0);
  }

  std::filesystem::path dir_;
  std::filesystem::path path_;
};

TEST_F(DatabaseTest, OpenExecPrepareAndBindRoundTrip) {
  database db = open_db();
  ASSERT_TRUE(db.exec("CREATE TABLE t (id INTEGER PRIMARY KEY, name TEXT, "
                      "data BLOB, score REAL)")
                  .has_value());
  auto insert = db.prepare("INSERT INTO t (name, data, score) VALUES (?, ?, ?)");
  ASSERT_TRUE(insert.has_value()) << insert.error().to_string();
  auto stmt = std::move(insert).take_value();
  ASSERT_TRUE(stmt.bind_text(1, "أحمد").has_value());
  const std::byte blob[] = {std::byte{0x01}, std::byte{0x02}, std::byte{0x03}};
  ASSERT_TRUE(stmt.bind_blob(2, blob).has_value());
  ASSERT_TRUE(stmt.bind_double(3, 2.5).has_value());
  auto stepped = stmt.step();
  ASSERT_TRUE(stepped.has_value());
  EXPECT_FALSE(stepped.value());
  EXPECT_EQ(db.changes(), 1);
  EXPECT_EQ(db.last_insert_rowid(), 1);

  auto select = db.prepare("SELECT name, data, score FROM t WHERE id = ?");
  ASSERT_TRUE(select.has_value());
  auto query = std::move(select).take_value();
  ASSERT_TRUE(query.bind_int64(1, 1).has_value());
  auto row = query.step();
  ASSERT_TRUE(row.has_value() && row.value());
  EXPECT_EQ(query.column_text(0), "أحمد");
  EXPECT_EQ(query.column_blob(1).size(), 3U);
  EXPECT_EQ(query.column_blob(1)[1], std::byte{0x02});
  EXPECT_DOUBLE_EQ(query.column_double(2), 2.5);
  EXPECT_FALSE(query.column_is_null(0));
}

TEST_F(DatabaseTest, MultiStatementSqlRejected) {
  database db = open_db();
  auto two = db.exec("CREATE TABLE a (x INTEGER); CREATE TABLE b (y INTEGER)");
  ASSERT_FALSE(two.has_value());
  EXPECT_EQ(two.error().code, qcore::errors::kInvalidArgument);
  auto trailing = db.prepare("SELECT 1; SELECT 2");
  EXPECT_FALSE(trailing.has_value());
  auto empty = db.exec("   ");
  EXPECT_FALSE(empty.has_value());
  EXPECT_EQ(empty.error().code, qcore::errors::kInvalidArgument);
}

TEST_F(DatabaseTest, TransactionRollbackOnDestructionAndCommit) {
  database db = open_db();
  ASSERT_TRUE(db.exec("CREATE TABLE t (x INTEGER)").has_value());
  {
    auto txn = db.begin_transaction();
    ASSERT_TRUE(txn.has_value());
    auto active = std::move(txn).take_value();
    ASSERT_TRUE(db.exec("INSERT INTO t VALUES (1)").has_value());
    // No commit: destruction must roll back.
  }
  EXPECT_EQ(count_rows(db, "t"), 0);
  {
    auto txn = db.begin_transaction();
    ASSERT_TRUE(txn.has_value());
    auto active = std::move(txn).take_value();
    ASSERT_TRUE(db.exec("INSERT INTO t VALUES (2)").has_value());
    ASSERT_TRUE(active.commit().has_value());
  }
  EXPECT_EQ(count_rows(db, "t"), 1);
}

TEST_F(DatabaseTest, NestedTransactionRejected) {
  database db = open_db();
  auto first = db.begin_transaction();
  ASSERT_TRUE(first.has_value());
  auto active = std::move(first).take_value();
  auto second = db.begin_transaction();
  EXPECT_FALSE(second.has_value());
  EXPECT_EQ(second.error().code, errors::kStorageDatabaseError);
  ASSERT_TRUE(active.rollback().has_value());
}

TEST_F(DatabaseTest, CorruptHeaderFailsClosed) {
  {
    database db = open_db();
    ASSERT_TRUE(db.exec("CREATE TABLE t (x INTEGER)").has_value());
  }
  auto bytes = read_bytes(path_);
  ASSERT_GT(bytes.size(), 100U);
  for (std::size_t i = 0; i < 16; ++i) {
    bytes[i] = static_cast<std::uint8_t>(0xA5);
  }
  std::ofstream output(path_, std::ios::binary | std::ios::trunc);
  output.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  output.close();

  auto opened = database::open(path_, 3);
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code, errors::kStorageCorruptionDetected);
}

TEST_F(DatabaseTest, NewerSchemaRejectedAndFileUnmodified) {
  {
    database db = open_db(2);
    ASSERT_TRUE(db.migrate({{1, {"CREATE TABLE t (x INTEGER)"}},
                            {2, {"INSERT INTO t VALUES (7)"}}})
                    .has_value());
    EXPECT_EQ(db.schema_version(), 2U);
  }
  const auto before = read_bytes(path_);
  auto opened = database::open(path_, 1);
  ASSERT_FALSE(opened.has_value());
  EXPECT_EQ(opened.error().code, errors::kStorageSchemaTooNew);
  EXPECT_EQ(read_bytes(path_), before);
}

TEST_F(DatabaseTest, MigrationAppliesWithVerifiedBackup) {
  database db = open_db();
  ASSERT_TRUE(db.migrate({{1, {"CREATE TABLE t (x INTEGER)",
                                "INSERT INTO t VALUES (1)"}}})
                  .has_value());
  ASSERT_TRUE(db.migrate({{1, {"CREATE TABLE t (x INTEGER)",
                                "INSERT INTO t VALUES (1)"}},
                           {2, {"ALTER TABLE t ADD COLUMN y TEXT",
                                "UPDATE t SET y = 'v2'"}}})
                  .has_value());
  EXPECT_EQ(db.schema_version(), 2U);
  EXPECT_EQ(count_rows(db, "t"), 1);

  const auto backups = backup_files();
  ASSERT_EQ(backups.size(), 2U);  // one before v1, one before v2
  // The v1 backup still opens at schema 1 with the pre-migration data.
  std::filesystem::path v1_backup;
  for (const auto& candidate : backups) {
    if (candidate.filename().string().find("-v1-") != std::string::npos) {
      v1_backup = candidate;
    }
  }
  ASSERT_FALSE(v1_backup.empty());
  auto restored = database::open(v1_backup, 1);
  ASSERT_TRUE(restored.has_value()) << restored.error().to_string();
  auto restored_db = std::move(restored).take_value();
  EXPECT_EQ(restored_db.schema_version(), 1U);
  EXPECT_EQ(count_rows(restored_db, "t"), 1);
}

TEST_F(DatabaseTest, MigrationSyntaxFailureRollsBack) {
  database db = open_db();
  ASSERT_TRUE(db.migrate({{1, {"CREATE TABLE t (x INTEGER)",
                                "INSERT INTO t VALUES (1)"}}})
                  .has_value());
  auto failed = db.migrate({{1, {"CREATE TABLE t (x INTEGER)"}},
                            {2, {"INSERT INTO t VALUES (2)",
                                 "THIS IS NOT SQL"}}});
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, errors::kStorageMigrationFailed);
  EXPECT_EQ(db.schema_version(), 1U);
  EXPECT_EQ(count_rows(db, "t"), 1);
}

TEST_F(DatabaseTest, MigrationConstraintFailureRollsBackData) {
  database db = open_db();
  ASSERT_TRUE(db.migrate({{1, {"CREATE TABLE t (x INTEGER UNIQUE)",
                                "INSERT INTO t VALUES (1)"}}})
                  .has_value());
  // First v2 insert succeeds, second violates UNIQUE: the whole step,
  // including the successful insert, must roll back.
  auto failed = db.migrate({{1, {"CREATE TABLE t (x INTEGER UNIQUE)"}},
                            {2, {"INSERT INTO t VALUES (2)",
                                 "INSERT INTO t VALUES (1)"}}});
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, errors::kStorageMigrationFailed);
  EXPECT_EQ(db.schema_version(), 1U);
  EXPECT_EQ(count_rows(db, "t"), 1);
}

TEST_F(DatabaseTest, BackupsNeverOverwritten) {
  {
    database db = open_db();
    ASSERT_TRUE(db.migrate({{1, {"CREATE TABLE t (x INTEGER)"}}}).has_value());
    ASSERT_TRUE(
        db.migrate({{1, {"CREATE TABLE t (x INTEGER)"}},
                    {2, {"INSERT INTO t VALUES (1)"}}})
            .has_value());
  }
  const auto first_round = backup_files();
  ASSERT_EQ(first_round.size(), 2U);
  {
    database db = open_db();
    ASSERT_TRUE(
        db.migrate({{1, {"CREATE TABLE t (x INTEGER)"}},
                    {2, {"INSERT INTO t VALUES (1)"}},
                    {3, {"INSERT INTO t VALUES (2)"}}})
            .has_value());
  }
  const auto second_round = backup_files();
  EXPECT_EQ(second_round.size(), 3U);
  for (const auto& earlier : first_round) {
    EXPECT_TRUE(std::filesystem::exists(earlier));
  }
}

TEST_F(DatabaseTest, ArabicPathEndToEnd) {
  const std::filesystem::path arabic_dir =
      dir_ / std::filesystem::path(std::u8string(u8"مجلد-البيانات"));
  std::filesystem::create_directories(arabic_dir);
  const std::filesystem::path arabic_db =
      arabic_dir / std::filesystem::path(std::u8string(u8"قاعدة.db"));

  auto opened = database::open(arabic_db, 2);
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  auto db = std::move(opened).take_value();
  ASSERT_TRUE(db.migrate({{1, {"CREATE TABLE t (name TEXT)"}},
                           {2, {"INSERT INTO t VALUES ('قاسم')"}}})
                  .has_value());
  auto select = db.prepare("SELECT name FROM t");
  ASSERT_TRUE(select.has_value());
  auto query = std::move(select).take_value();
  auto row = query.step();
  ASSERT_TRUE(row.has_value() && row.value());
  EXPECT_EQ(query.column_text(0), "قاسم");

  bool backup_found = false;
  for (const auto& entry : std::filesystem::directory_iterator(arabic_dir)) {
    const std::u8string name = entry.path().filename().u8string();
    if (name.find(u8".pre-migration-") != std::u8string::npos) {
      backup_found = true;
      // The backup name must carry the FULL original database filename,
      // not just the ASCII suffix (guards the no-narrow-conversion rule).
      EXPECT_NE(name.find(arabic_db.filename().u8string()),
                std::u8string::npos)
          << "backup name lost the original Arabic filename";
    }
  }
  EXPECT_TRUE(backup_found);
}

}  // namespace
