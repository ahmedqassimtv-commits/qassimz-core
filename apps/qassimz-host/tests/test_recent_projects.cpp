// apps/qassimz-host — the home screen's recent-project list: the
// storage migration that creates its table, the store over it, and the
// bridge shapes the UI contract fixes.
//
// Every test names the failure it catches. The database is the real
// one (qcore-storage over a temp file) and the migration is the host's
// own host_migrations(), so nothing here asserts against a copy of the
// schema.
#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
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
#include "qcore/storage/database.hpp"

#include "recent_projects.hpp"
#include "recent_projects_bridge.hpp"

namespace {

using qassimz::host_app::list_recent_request;
using qassimz::host_app::recent_project_entry;
using qassimz::host_app::recent_project_page;
using qassimz::host_app::recent_projects;
using qassimz::host_app::remove_recent_request;
namespace json = qcore::json;

std::string pid_text() {
#ifdef _WIN32
  return std::to_string(static_cast<unsigned long>(::GetCurrentProcessId()));
#else
  return std::to_string(static_cast<long long>(::getpid()));
#endif
}

recent_project_entry make_entry(const std::string& project_id,
                                const std::string& last_opened_utc,
                                const std::filesystem::path& path) {
  recent_project_entry entry;
  entry.project_id = project_id;
  entry.name = "Project " + project_id;
  entry.format = "qdt";
  entry.path = path;
  entry.last_opened_utc = last_opened_utc;
  return entry;
}

class RecentProjectsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    const std::string test_name =
        ::testing::UnitTest::GetInstance()->current_test_info()->name();
    root_ = std::filesystem::temp_directory_path() /
            ("qassimz-recent-" + test_name + "-" + pid_text());
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
    std::filesystem::create_directories(root_);
    database_path_ = root_ / "qassimz.db";
  }

  void TearDown() override {
    std::error_code ec;
    std::filesystem::remove_all(root_, ec);
  }

  // The database exactly as version 1 left it: host_meta only, carrying
  // one run's start bookkeeping, at user_version 1.
  void write_version_one_database() {
    auto opened =
        qcore::storage::database::open(database_path_, 1);
    ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
    auto db = std::move(opened).take_value();
    ASSERT_TRUE(db
                    .exec("CREATE TABLE host_meta (key TEXT PRIMARY KEY, "
                          "value TEXT NOT NULL)")
                    .has_value());
    ASSERT_TRUE(db
                    .exec("INSERT INTO host_meta(key, value) "
                          "VALUES('start_count', '7')")
                    .has_value());
    ASSERT_TRUE(db
                    .exec("INSERT INTO host_meta(key, value) "
                          "VALUES('clean_shutdown', '1')")
                    .has_value());
    ASSERT_TRUE(db.exec("PRAGMA user_version = 1").has_value());
  }

  // The database at the host's current version, migrated the way
  // storage_runtime::open migrates it (open at the supported maximum,
  // then migrate everything the host declares).
  std::unique_ptr<qcore::storage::database> open_current() {
    auto opened = qcore::storage::database::open(
        database_path_, qcore::host::kHostSchemaVersion);
    EXPECT_TRUE(opened.has_value()) << opened.error().to_string();
    if (!opened.has_value()) {
      return nullptr;
    }
    auto db = std::make_unique<qcore::storage::database>(
        std::move(opened).take_value());
    const qcore::result<void> migrated =
        db->migrate(qcore::host::host_migrations());
    EXPECT_TRUE(migrated.has_value()) << migrated.error().to_string();
    return db;
  }

  // Reads one host_meta value, or "<absent>".
  std::string meta_value(qcore::storage::database& db,
                         const std::string& key) {
    auto prepared = db.prepare("SELECT value FROM host_meta WHERE key = ?1");
    if (!prepared.has_value()) {
      return "<prepare failed>";
    }
    auto stmt = std::move(prepared).take_value();
    if (!stmt.bind_text(1, key).has_value()) {
      return "<bind failed>";
    }
    const auto row = stmt.step();
    if (!row.has_value() || !row.value()) {
      return "<absent>";
    }
    return std::string(stmt.column_text(0));
  }

  std::int64_t table_count(qcore::storage::database& db,
                           const std::string& table) {
    auto prepared = db.prepare("SELECT COUNT(*) FROM " + table);
    if (!prepared.has_value()) {
      return -1;
    }
    auto stmt = std::move(prepared).take_value();
    const auto row = stmt.step();
    if (!row.has_value() || !row.value()) {
      return -1;
    }
    return stmt.column_int64(0);
  }

  std::filesystem::path root_;
  std::filesystem::path database_path_;
};

// Catches: the version 2 schema being created by wiping the database, by
// recreating host_meta, or by leaving an existing v1 database at v1 with
// the new table bolted on outside the version mechanism. The upgrade
// must be a forward migration: version 1 data intact, version bumped,
// new table present and empty.
TEST_F(RecentProjectsTest, MigrationFromVersionOneKeepsHostMeta) {
  write_version_one_database();
  auto opened = qcore::storage::database::open(
      database_path_, qcore::host::kHostSchemaVersion);
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  auto db = std::move(opened).take_value();
  // The premise, read from the file rather than assumed.
  ASSERT_EQ(db.schema_version(), 1u);

  const qcore::result<void> migrated =
      db.migrate(qcore::host::host_migrations());
  ASSERT_TRUE(migrated.has_value()) << migrated.error().to_string();

  EXPECT_EQ(db.schema_version(), qcore::host::kHostSchemaVersion);
  EXPECT_EQ(meta_value(db, "start_count"), "7");
  EXPECT_EQ(meta_value(db, "clean_shutdown"), "1");
  EXPECT_EQ(table_count(db, "recent_projects"), 0);
}

// Catches: a migration that is only safe once. The second run must be a
// no-op — same version, no error, no data touched — because a restored
// backup or an interrupted start can put the runtime back through it.
TEST_F(RecentProjectsTest, MigrationIsSafeToRunTwice) {
  write_version_one_database();
  auto opened = qcore::storage::database::open(
      database_path_, qcore::host::kHostSchemaVersion);
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  auto db = std::move(opened).take_value();
  ASSERT_TRUE(db.migrate(qcore::host::host_migrations()).has_value());

  recent_projects store(&db);
  ASSERT_TRUE(
      store.record(make_entry("p1", "2026-12-11T09:00:00Z",
                              root_ / "p1.qdt"))
          .has_value());

  const qcore::result<void> again =
      db.migrate(qcore::host::host_migrations());
  ASSERT_TRUE(again.has_value()) << again.error().to_string();
  EXPECT_EQ(db.schema_version(), qcore::host::kHostSchemaVersion);
  EXPECT_EQ(meta_value(db, "start_count"), "7");
  // The row recorded before the second run is still there: a re-run did
  // not drop and recreate the table.
  EXPECT_EQ(table_count(db, "recent_projects"), 1);

  // And a fresh open of the same file, then a third migrate, is still a
  // no-op.
  auto reopened = qcore::storage::database::open(
      database_path_, qcore::host::kHostSchemaVersion);
  ASSERT_TRUE(reopened.has_value()) << reopened.error().to_string();
  auto second = std::move(reopened).take_value();
  EXPECT_EQ(second.schema_version(), qcore::host::kHostSchemaVersion);
  EXPECT_TRUE(second.migrate(qcore::host::host_migrations()).has_value());
  EXPECT_EQ(table_count(second, "recent_projects"), 1);
}

// Catches: an empty list answered with a missing field, a null, or an
// error. Zero rows is a normal state (a new install), and the reply must
// still carry all four fields with "recent" an empty object.
TEST_F(RecentProjectsTest, ListWithZeroRowsReturnsAnEmptyPage) {
  auto db = open_current();
  ASSERT_NE(db, nullptr);
  recent_projects store(db.get());

  const qcore::result<recent_project_page> page = store.list("", 20);
  ASSERT_TRUE(page.has_value()) << page.error().to_string();
  EXPECT_TRUE(page.value().rows.empty());
  EXPECT_FALSE(page.value().has_more);
  EXPECT_TRUE(page.value().next_cursor.empty());

  const json::value reply =
      qassimz::host_app::make_list_recent_reply(page.value());
  const json::value* const recent = reply.find("recent");
  ASSERT_NE(recent, nullptr);
  ASSERT_TRUE(recent->is_object());
  EXPECT_FALSE(recent->is_array());
  // The count is a member of the list object, not a sibling of it, and it
  // is the only key on an empty page.
  EXPECT_EQ(reply.find("recent_count"), nullptr);
  const json::value* const count = recent->find("recent_count");
  ASSERT_NE(count, nullptr);
  ASSERT_TRUE(count->is_integer());
  const auto count_value = count->as_integer();
  ASSERT_TRUE(count_value.has_value());
  EXPECT_EQ(count_value.value(), 0);
  EXPECT_EQ(recent->as_object().size(), 1u);
  const json::value* const next_cursor = reply.find("next_cursor");
  ASSERT_NE(next_cursor, nullptr);
  ASSERT_TRUE(next_cursor->is_string());
  EXPECT_TRUE(next_cursor->as_string().empty());
  const json::value* const has_more = reply.find("has_more");
  ASSERT_NE(has_more, nullptr);
  ASSERT_TRUE(has_more->is_boolean());
  EXPECT_FALSE(has_more->as_boolean());
}

// Catches: a cursor that repeats or skips rows. Page one is the two
// newest rows and says more exist; page two, asked for with the cursor
// page one returned, is the remaining row and says it is the last.
TEST_F(RecentProjectsTest, ListWithACursorReturnsTheNextPage) {
  auto db = open_current();
  ASSERT_NE(db, nullptr);
  recent_projects store(db.get());
  ASSERT_TRUE(store
                  .record(make_entry("p1", "2026-12-11T09:00:00Z",
                                     root_ / "p1.qdt"))
                  .has_value());
  ASSERT_TRUE(store
                  .record(make_entry("p2", "2026-12-11T10:00:00Z",
                                     root_ / "p2.qdt"))
                  .has_value());
  ASSERT_TRUE(store
                  .record(make_entry("p3", "2026-12-11T11:00:00Z",
                                     root_ / "p3.qdt"))
                  .has_value());

  const qcore::result<recent_project_page> first = store.list("", 2);
  ASSERT_TRUE(first.has_value()) << first.error().to_string();
  ASSERT_EQ(first.value().rows.size(), 2u);
  EXPECT_EQ(first.value().rows[0].project_id, "p3");
  EXPECT_EQ(first.value().rows[1].project_id, "p2");
  EXPECT_TRUE(first.value().has_more);
  EXPECT_EQ(first.value().next_cursor,
            recent_projects::make_cursor("2026-12-11T10:00:00Z", "p2"));

  const qcore::result<recent_project_page> second =
      store.list(first.value().next_cursor, 2);
  ASSERT_TRUE(second.has_value()) << second.error().to_string();
  ASSERT_EQ(second.value().rows.size(), 1u);
  EXPECT_EQ(second.value().rows[0].project_id, "p1");
  EXPECT_FALSE(second.value().has_more);
  EXPECT_TRUE(second.value().next_cursor.empty());
}

// Catches: a list that reports a deleted project file as present, or a
// present one as missing. missing is a status check at read time, not a
// stored flag: the file can be moved while the app is closed.
TEST_F(RecentProjectsTest, ListMarksAMissingFile) {
  auto db = open_current();
  ASSERT_NE(db, nullptr);
  recent_projects store(db.get());
  const std::filesystem::path present = root_ / "present.qdt";
  {
    std::ofstream out(present, std::ios::binary | std::ios::trunc);
    out << "project";
  }
  ASSERT_TRUE(store
                  .record(make_entry("here", "2026-12-11T11:00:00Z", present))
                  .has_value());
  ASSERT_TRUE(store
                  .record(make_entry("gone", "2026-12-11T10:00:00Z",
                                     root_ / "gone" / "gone.qdt"))
                  .has_value());

  const qcore::result<recent_project_page> page = store.list("", 10);
  ASSERT_TRUE(page.has_value()) << page.error().to_string();
  ASSERT_EQ(page.value().rows.size(), 2u);
  EXPECT_EQ(page.value().rows[0].project_id, "here");
  EXPECT_FALSE(page.value().rows[0].missing);
  EXPECT_EQ(page.value().rows[1].project_id, "gone");
  EXPECT_TRUE(page.value().rows[1].missing);
}

// Catches: a remove of an id that is not there being reported as a
// failure, which would make the UI show an error for an ordinary
// double-click or a second window's stale list. It is an answer, not an
// error: removed = false.
TEST_F(RecentProjectsTest, RemoveOfAnUnknownIdReturnsRemovedFalse) {
  auto db = open_current();
  ASSERT_NE(db, nullptr);
  recent_projects store(db.get());

  const qcore::result<bool> removed = store.remove("never-recorded");
  ASSERT_TRUE(removed.has_value()) << removed.error().to_string();
  EXPECT_FALSE(removed.value());
  const json::value reply =
      qassimz::host_app::make_remove_recent_reply(removed.value());
  const json::value* const flag = reply.find("removed");
  ASSERT_NE(flag, nullptr);
  ASSERT_TRUE(flag->is_boolean());
  EXPECT_FALSE(flag->as_boolean());
  // The reply carries that one field and nothing else.
  EXPECT_EQ(reply.as_object().size(), 1u);
}

// Catches: a remove that reports success without removing anything (the
// false case above would still pass if remove never deleted a row).
TEST_F(RecentProjectsTest, RemoveOfAKnownIdReturnsRemovedTrue) {
  auto db = open_current();
  ASSERT_NE(db, nullptr);
  recent_projects store(db.get());
  ASSERT_TRUE(store
                  .record(make_entry("p1", "2026-12-11T09:00:00Z",
                                     root_ / "p1.qdt"))
                  .has_value());

  const qcore::result<bool> removed = store.remove("p1");
  ASSERT_TRUE(removed.has_value()) << removed.error().to_string();
  EXPECT_TRUE(removed.value());
  const qcore::result<recent_project_page> page = store.list("", 10);
  ASSERT_TRUE(page.has_value()) << page.error().to_string();
  EXPECT_TRUE(page.value().rows.empty());
  // Removing it twice is still an answer, not an error.
  const qcore::result<bool> again = store.remove("p1");
  ASSERT_TRUE(again.has_value()) << again.error().to_string();
  EXPECT_FALSE(again.value());
}

// Catches: a row whose ordering key cannot be compared as text (a stamp
// in another shape would sort by accident), and a project id that would
// break the cursor's separator. Both are refused at the write, where the
// caller can see it, instead of corrupting the list later.
TEST_F(RecentProjectsTest, RecordRejectsRowsThatWouldBreakTheOrder) {
  auto db = open_current();
  ASSERT_NE(db, nullptr);
  recent_projects store(db.get());

  recent_project_entry entry =
      make_entry("p1", "2026-12-11 09:00:00", root_ / "p1.qdt");
  const qcore::result<void> spaced = store.record(entry);
  ASSERT_FALSE(spaced.has_value());
  EXPECT_EQ(spaced.error().code, qcore::errors::kInvalidArgument);

  entry.last_opened_utc = "2026-13-11T09:00:00Z";  // month 13
  const qcore::result<void> out_of_range = store.record(entry);
  ASSERT_FALSE(out_of_range.has_value());
  EXPECT_EQ(out_of_range.error().code, qcore::errors::kInvalidArgument);

  entry = make_entry("p1|p2", "2026-12-11T09:00:00Z", root_ / "p1.qdt");
  const qcore::result<void> separated = store.record(entry);
  ASSERT_FALSE(separated.has_value());
  EXPECT_EQ(separated.error().code, qcore::errors::kInvalidArgument);

  entry = make_entry("p1", "2026-12-11T09:00:00Z",
                     std::filesystem::path("C:/work/"));
  const qcore::result<void> no_file_name = store.record(entry);
  ASSERT_FALSE(no_file_name.has_value());
  EXPECT_EQ(no_file_name.error().code, qcore::errors::kInvalidArgument);

  // Nothing was written by any of the refusals.
  EXPECT_EQ(table_count(*db, "recent_projects"), 0);
}

// Catches: a cursor that only works while the row it points at still
// exists. The cursor carries its own key, so removing the last row of
// page one between two requests must not lose the rest of the list.
TEST_F(RecentProjectsTest, CursorSurvivesTheAnchorBeingRemoved) {
  auto db = open_current();
  ASSERT_NE(db, nullptr);
  recent_projects store(db.get());
  const struct {
    const char* id;
    const char* stamp;
  } rows[] = {{"p1", "2026-12-11T09:00:00Z"},
              {"p2", "2026-12-11T10:00:00Z"},
              {"p3", "2026-12-11T11:00:00Z"}};
  for (const auto& row : rows) {
    ASSERT_TRUE(store
                    .record(make_entry(row.id, row.stamp,
                                       root_ / (std::string(row.id) +
                                                ".qdt")))
                    .has_value());
  }
  const qcore::result<recent_project_page> first = store.list("", 2);
  ASSERT_TRUE(first.has_value()) << first.error().to_string();
  ASSERT_TRUE(first.value().has_more);
  const std::string cursor = first.value().next_cursor;
  // The anchor of that cursor is p2; remove it, as the UI may between
  // two scroll positions.
  ASSERT_TRUE(store.remove("p2").has_value());

  const qcore::result<recent_project_page> second = store.list(cursor, 2);
  ASSERT_TRUE(second.has_value()) << second.error().to_string();
  ASSERT_EQ(second.value().rows.size(), 1u);
  EXPECT_EQ(second.value().rows[0].project_id, "p1");
}

// Catches: a handler that runs on a payload the contract does not
// describe — an extra field, a cursor this app never produced, a limit
// outside the range, a missing field. Each is bad_payload, decided
// before any SQL runs.
TEST_F(RecentProjectsTest, ValidatorsRefusePayloadsOutsideTheContract) {
  const json::value good_list = json::value::object(
      {{"cursor", json::value::string("")},
       {"limit", json::value::integer(20)}});
  EXPECT_TRUE(qassimz::host_app::validate_list_recent_request(good_list));
  list_recent_request parsed;
  ASSERT_TRUE(qassimz::host_app::read_list_recent_request(good_list, parsed));
  EXPECT_TRUE(parsed.cursor.empty());
  EXPECT_EQ(parsed.limit, 20u);

  // The cursor may be left out: an omitted cursor is the first page, not
  // a refusal. A page that forgets the field must still get its list.
  const json::value no_cursor = json::value::object(
      {{"limit", json::value::integer(20)}});
  EXPECT_TRUE(qassimz::host_app::validate_list_recent_request(no_cursor));
  list_recent_request parsed_no_cursor;
  parsed_no_cursor.cursor = "stale";
  ASSERT_TRUE(
      qassimz::host_app::read_list_recent_request(no_cursor, parsed_no_cursor));
  EXPECT_TRUE(parsed_no_cursor.cursor.empty());
  EXPECT_EQ(parsed_no_cursor.limit, 20u);

  const json::value good_page = json::value::object(
      {{"cursor", json::value::string(
                      recent_projects::make_cursor("2026-12-11T09:00:00Z",
                                                   "p1"))},
       {"limit", json::value::integer(5)}});
  EXPECT_TRUE(qassimz::host_app::validate_list_recent_request(good_page));

  // An extra field is not part of the shape.
  EXPECT_FALSE(qassimz::host_app::validate_list_recent_request(
      json::value::object({{"cursor", json::value::string("")},
                           {"limit", json::value::integer(20)},
                           {"offset", json::value::integer(0)}})));
  // "limit" is the one required field.
  EXPECT_FALSE(qassimz::host_app::validate_list_recent_request(
      json::value::object({{"cursor", json::value::string("")}})));
  EXPECT_FALSE(qassimz::host_app::validate_list_recent_request(
      json::value::object(json::value::object_type{})));
  // The cursor is not a string.
  EXPECT_FALSE(qassimz::host_app::validate_list_recent_request(
      json::value::object({{"cursor", json::value::integer(0)},
                           {"limit", json::value::integer(20)}})));
  // The cursor is not one this app produced.
  EXPECT_FALSE(qassimz::host_app::validate_list_recent_request(
      json::value::object({{"cursor", json::value::string("page-2")},
                           {"limit", json::value::integer(20)}})));
  EXPECT_FALSE(qassimz::host_app::validate_list_recent_request(
      json::value::object(
          {{"cursor", json::value::string("2026-12-11T09:00:00Z|")},
           {"limit", json::value::integer(20)}})));
  // The limit is out of range, zero, or not an integer.
  EXPECT_FALSE(qassimz::host_app::validate_list_recent_request(
      json::value::object(
          {{"cursor", json::value::string("")},
           {"limit", json::value::integer(
                         static_cast<std::int64_t>(
                             recent_projects::kMaxListLimit) +
                         1)}})));
  EXPECT_FALSE(qassimz::host_app::validate_list_recent_request(
      json::value::object({{"cursor", json::value::string("")},
                           {"limit", json::value::integer(0)}})));
  EXPECT_FALSE(qassimz::host_app::validate_list_recent_request(
      json::value::object({{"cursor", json::value::string("")},
                           {"limit", json::value::string("20")}})));
  // Not an object at all.
  EXPECT_FALSE(qassimz::host_app::validate_list_recent_request(
      json::value::string("home.list_recent")));

  const json::value good_remove =
      json::value::object({{"project_id", json::value::string("p1")}});
  EXPECT_TRUE(qassimz::host_app::validate_remove_recent_request(good_remove));
  remove_recent_request remove_parsed;
  ASSERT_TRUE(
      qassimz::host_app::read_remove_recent_request(good_remove, remove_parsed));
  EXPECT_EQ(remove_parsed.project_id, "p1");

  EXPECT_FALSE(qassimz::host_app::validate_remove_recent_request(
      json::value::object({{"project_id", json::value::string("")}})));
  EXPECT_FALSE(qassimz::host_app::validate_remove_recent_request(
      json::value::object({{"project_id", json::value::string("p1")},
                           {"force", json::value::boolean(true)}})));
  EXPECT_FALSE(qassimz::host_app::validate_remove_recent_request(
      json::value::object({{"id", json::value::string("p1")}})));
  EXPECT_FALSE(qassimz::host_app::validate_remove_recent_request(
      json::value::object({{"project_id", json::value::integer(1)}})));
}

// Catches: a reply that drifts from the UI contract — an array where the
// protocol has none, a gap in the numeric keys, a renamed or missing
// field, or a full path leaking to the page. The last one is the rule
// that a path never leaves the bridge: file_name only.
TEST_F(RecentProjectsTest, ListReplyCarriesTheContractShapeAndNoPath) {
  auto db = open_current();
  ASSERT_NE(db, nullptr);
  recent_projects store(db.get());
  ASSERT_TRUE(store
                  .record(make_entry("p1", "2026-12-11T09:00:00Z",
                                     root_ / "sub" / "poster.qdt"))
                  .has_value());
  ASSERT_TRUE(store
                  .record(make_entry("p2", "2026-12-11T10:00:00Z",
                                     root_ / "card.qdt"))
                  .has_value());

  const qcore::result<recent_project_page> page = store.list("", 10);
  ASSERT_TRUE(page.has_value()) << page.error().to_string();
  const json::value reply =
      qassimz::host_app::make_list_recent_reply(page.value());

  // Three keys at the top: the list, the cursor and the flag. The count is
  // inside the list object.
  EXPECT_EQ(reply.as_object().size(), 3u);
  EXPECT_EQ(reply.find("recent_count"), nullptr);
  const json::value* const recent = reply.find("recent");
  ASSERT_NE(recent, nullptr);
  ASSERT_TRUE(recent->is_object());
  EXPECT_FALSE(recent->is_array());
  const json::value* const count = recent->find("recent_count");
  ASSERT_NE(count, nullptr);
  ASSERT_TRUE(count->is_integer());
  EXPECT_EQ(count->as_integer().value(), 2);
  const json::value* const has_more = reply.find("has_more");
  ASSERT_NE(has_more, nullptr);
  ASSERT_TRUE(has_more->is_boolean());
  EXPECT_FALSE(has_more->as_boolean());
  const json::value* const next_cursor = reply.find("next_cursor");
  ASSERT_NE(next_cursor, nullptr);
  ASSERT_TRUE(next_cursor->is_string());

  // Contiguous "0".."N-1" keys, in page order, each entry exactly the
  // six contract fields.
  const json::value::object_type& entries = recent->as_object();
  ASSERT_EQ(entries.size(), 3u);
  EXPECT_EQ(entries[0].first, std::string("recent_count"));
  for (std::size_t index = 1; index < entries.size(); ++index) {
    EXPECT_EQ(entries[index].first, std::to_string(index - 1));
    const json::value& item = entries[index].second;
    ASSERT_TRUE(item.is_object());
    EXPECT_EQ(item.as_object().size(), 6u);
    EXPECT_EQ(item.find("path"), nullptr);
    EXPECT_NE(item.find("file_name"), nullptr);
    EXPECT_NE(item.find("project_id"), nullptr);
    EXPECT_NE(item.find("name"), nullptr);
    EXPECT_NE(item.find("format"), nullptr);
    EXPECT_NE(item.find("last_opened_utc"), nullptr);
    EXPECT_NE(item.find("missing"), nullptr);
  }
  EXPECT_EQ(entries[1].second.find("project_id")->as_string(), "p2");
  EXPECT_EQ(entries[1].second.find("file_name")->as_string(), "card.qdt");
  // The nested path of the first entry is recorded but never sent: only
  // its last component is.
  EXPECT_EQ(entries[2].second.find("file_name")->as_string(), "poster.qdt");
  EXPECT_EQ(entries[2].second.find("format")->as_string(), "qdt");
  EXPECT_EQ(entries[2].second.find("last_opened_utc")->as_string(),
            "2026-12-11T09:00:00Z");
  EXPECT_TRUE(entries[2].second.find("missing")->as_boolean());
}

// Catches: a count emitted beside the list instead of inside it. The reader
// here is the one docs/ENGINE_API.md describes - hold the list object, read
// its count, walk 0..count-1 - so it finds nothing the moment the count moves
// out to a sibling, which is exactly how the font panel came up empty.
TEST_F(RecentProjectsTest, TheDocumentedReaderFindsEveryRecentEntry) {
  auto db = open_current();
  ASSERT_NE(db, nullptr);
  recent_projects store(db.get());
  ASSERT_TRUE(store
                  .record(make_entry("p1", "2026-12-11T09:00:00Z",
                                     root_ / "p1.qdt"))
                  .has_value());
  ASSERT_TRUE(store
                  .record(make_entry("p2", "2026-12-11T10:00:00Z",
                                     root_ / "p2.qdt"))
                  .has_value());

  const qcore::result<recent_project_page> page = store.list("", 20);
  ASSERT_TRUE(page.has_value()) << page.error().to_string();
  const json::value reply =
      qassimz::host_app::make_list_recent_reply(page.value());

  // The reader, written to the rule rather than to the payload.
  const auto list_of = [](const json::value& object,
                          const char* count_key) {
    std::vector<const json::value*> items;
    if (!object.is_object()) {
      return items;
    }
    const json::value* const count = object.find(count_key);
    if (count == nullptr || !count->is_integer()) {
      return items;
    }
    const auto total = count->as_integer();
    if (!total.has_value()) {
      return items;
    }
    for (std::int64_t index = 0; index < total.value(); ++index) {
      const json::value* const item =
          object.find(std::to_string(index).c_str());
      if (item != nullptr) {
        items.push_back(item);
      }
    }
    return items;
  };

  const json::value* const recent = reply.find("recent");
  ASSERT_NE(recent, nullptr);
  const std::vector<const json::value*> found =
      list_of(*recent, "recent_count");
  EXPECT_EQ(found.size(), page.value().rows.size());
  ASSERT_EQ(found.size(), 2u);
  for (const json::value* entry : found) {
    EXPECT_FALSE(entry->find("project_id")->as_string().empty());
    EXPECT_FALSE(entry->find("file_name")->as_string().empty());
  }
  EXPECT_EQ(found[0]->find("project_id")->as_string(), "p2");
  EXPECT_EQ(found[1]->find("project_id")->as_string(), "p1");
}

}  // namespace
