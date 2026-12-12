// apps/qassimz-host — the recent-project list's storage side.
//
// The table is created by the host's schema migration v2
// (engine/qcore-host/src/host_schema.cpp); this class never creates or
// alters it. Prepared statements only, values always bound.
#include "recent_projects.hpp"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/path_text.hpp"
#include "qcore/storage/database.hpp"

namespace qassimz::host_app {
namespace {

constexpr char kCategory[] = "qassimz.host.recent";

qcore::error invalid_argument(const std::string& message) {
  return qcore::make_error(qcore::errors::kInvalidArgument, message,
                           kCategory);
}

bool is_digit(char character) {
  return character >= '0' && character <= '9';
}

// Canonical ISO-8601 UTC: exactly "YYYY-MM-DDTHH:MM:SSZ", in range.
// Fixed width is the property the list depends on — it is what makes
// the TEXT ordering of last_opened_utc chronological.
bool is_canonical_utc(const std::string& text) {
  if (text.size() != 20) {
    return false;
  }
  constexpr std::size_t kDigitPositions[] = {0,  1,  2,  3,  5,  6,  8,
                                             9,  11, 12, 14, 15, 17, 18};
  for (const std::size_t position : kDigitPositions) {
    if (!is_digit(text[position])) {
      return false;
    }
  }
  if (text[4] != '-' || text[7] != '-' || text[10] != 'T' ||
      text[13] != ':' || text[16] != ':' || text[19] != 'Z') {
    return false;
  }
  const auto two_digits = [&text](std::size_t position) {
    return (text[position] - '0') * 10 + (text[position + 1] - '0');
  };
  const int month = two_digits(5);
  const int day = two_digits(8);
  const int hour = two_digits(11);
  const int minute = two_digits(14);
  const int second = two_digits(17);
  return month >= 1 && month <= 12 && day >= 1 && day <= 31 && hour <= 23 &&
         minute <= 59 && second <= 59;
}

// The last path component: the only path-derived value the list carries.
std::string file_name_of(const std::filesystem::path& path) {
  const std::filesystem::path name = path.filename();
  return name.empty() ? std::string{} : qcore::path_to_utf8(name);
}

bool file_is_present(const std::filesystem::path& path) {
  std::error_code ec;
  const bool present = std::filesystem::exists(path, ec);
  // A status check that failed is not proof the file is there.
  return present && !ec;
}

qcore::result<void> bind_row(qcore::storage::statement& stmt,
                             const recent_project_entry& entry,
                             const std::string& file_name,
                             const std::string& path_text) {
  const std::string_view values[] = {entry.project_id,  entry.name,
                                     file_name,         entry.format,
                                     path_text,         entry.last_opened_utc};
  for (std::size_t index = 0; index < std::size(values); ++index) {
    qcore::result<void> bound =
        stmt.bind_text(static_cast<int>(index) + 1, values[index]);
    if (!bound.has_value()) {
      return bound;
    }
  }
  return qcore::result<void>::ok();
}

}  // namespace

recent_projects::recent_projects(qcore::storage::database* database) noexcept
    : database_(database) {}

bool recent_projects::is_valid_cursor(const std::string& cursor) {
  return cursor.empty() || parse_cursor(cursor).has_value();
}

std::string recent_projects::make_cursor(const std::string& last_opened_utc,
                                         const std::string& project_id) {
  std::string cursor;
  cursor.reserve(last_opened_utc.size() + 1 + project_id.size());
  cursor += last_opened_utc;
  cursor += '|';
  cursor += project_id;
  return cursor;
}

qcore::result<recent_projects::cursor_parts> recent_projects::parse_cursor(
    const std::string& cursor) {
  using parts_result = qcore::result<cursor_parts>;
  const std::size_t separator = cursor.find('|');
  if (separator == std::string::npos) {
    return parts_result::err(invalid_argument("cursor is malformed"));
  }
  std::string stamp = cursor.substr(0, separator);
  std::string id = cursor.substr(separator + 1);
  if (!is_canonical_utc(stamp) || id.empty() ||
      id.find('|') != std::string::npos) {
    return parts_result::err(invalid_argument("cursor is malformed"));
  }
  return parts_result::ok(cursor_parts{std::move(stamp), std::move(id)});
}

qcore::result<void> recent_projects::record(const recent_project_entry& entry) {
  using void_result = qcore::result<void>;
  if (database_ == nullptr) {
    return void_result::err(invalid_argument("storage is not available"));
  }
  if (entry.project_id.empty()) {
    return void_result::err(invalid_argument("project_id must not be empty"));
  }
  if (entry.project_id.find('|') != std::string::npos) {
    return void_result::err(invalid_argument(
        "project_id must not contain '|', the cursor separator"));
  }
  if (!is_canonical_utc(entry.last_opened_utc)) {
    return void_result::err(invalid_argument(
        "last_opened_utc must be canonical ISO-8601 UTC "
        "(YYYY-MM-DDTHH:MM:SSZ)"));
  }
  const std::string file_name = file_name_of(entry.path);
  if (file_name.empty()) {
    return void_result::err(
        invalid_argument("path must name a file, not a directory"));
  }

  // INSERT OR REPLACE: the primary key decides, and every column is
  // supplied, so replacing a row loses nothing.
  qcore::result<qcore::storage::statement> prepared = database_->prepare(
      "INSERT OR REPLACE INTO recent_projects(project_id, name, file_name, "
      "format, path, last_opened_utc) VALUES(?1, ?2, ?3, ?4, ?5, ?6)");
  if (!prepared.has_value()) {
    return void_result::err(prepared.error());
  }
  qcore::storage::statement stmt = std::move(prepared).take_value();
  const std::string path_text = qcore::path_to_utf8(entry.path);
  qcore::result<void> bound = bind_row(stmt, entry, file_name, path_text);
  if (!bound.has_value()) {
    return bound;
  }
  const qcore::result<bool> stepped = stmt.step();
  if (!stepped.has_value()) {
    return void_result::err(stepped.error());
  }
  return void_result::ok();
}

qcore::result<recent_project_page> recent_projects::list(
    const std::string& cursor, std::size_t limit) const {
  using page_result = qcore::result<recent_project_page>;
  if (database_ == nullptr) {
    return page_result::err(invalid_argument("storage is not available"));
  }
  const std::size_t page_size =
      std::min(std::max<std::size_t>(limit, 1), kMaxListLimit);
  std::string cursor_stamp;
  std::string cursor_id;
  if (!cursor.empty()) {
    const qcore::result<cursor_parts> parts = parse_cursor(cursor);
    if (!parts.has_value()) {
      return page_result::err(parts.error());
    }
    cursor_stamp = parts.value().last_opened_utc;
    cursor_id = parts.value().project_id;
  }
  // One row beyond the page says whether another page exists, without a
  // second COUNT query.
  const std::int64_t fetch = static_cast<std::int64_t>(page_size) + 1;

  const char* const select_columns =
      "SELECT project_id, name, file_name, format, path, last_opened_utc "
      "FROM recent_projects ";
  const std::string sql =
      cursor.empty()
          ? std::string(select_columns) +
                "ORDER BY last_opened_utc DESC, project_id DESC LIMIT ?1"
          : std::string(select_columns) +
                "WHERE (last_opened_utc < ?1) OR (last_opened_utc = ?1 AND "
                "project_id < ?2) ORDER BY last_opened_utc DESC, project_id "
                "DESC LIMIT ?3";
  qcore::result<qcore::storage::statement> prepared = database_->prepare(sql);
  if (!prepared.has_value()) {
    return page_result::err(prepared.error());
  }
  qcore::storage::statement stmt = std::move(prepared).take_value();
  int limit_index = 1;
  if (!cursor.empty()) {
    const qcore::result<void> stamp_bound = stmt.bind_text(1, cursor_stamp);
    if (!stamp_bound.has_value()) {
      return page_result::err(stamp_bound.error());
    }
    const qcore::result<void> id_bound = stmt.bind_text(2, cursor_id);
    if (!id_bound.has_value()) {
      return page_result::err(id_bound.error());
    }
    limit_index = 3;
  }
  const qcore::result<void> limit_bound = stmt.bind_int64(limit_index, fetch);
  if (!limit_bound.has_value()) {
    return page_result::err(limit_bound.error());
  }

  recent_project_page page;
  while (true) {
    const qcore::result<bool> row = stmt.step();
    if (!row.has_value()) {
      return page_result::err(row.error());
    }
    if (!row.value()) {
      break;
    }
    recent_project_row item;
    item.project_id = std::string(stmt.column_text(0));
    item.name = std::string(stmt.column_text(1));
    item.file_name = std::string(stmt.column_text(2));
    item.format = std::string(stmt.column_text(3));
    const std::string recorded_path = std::string(stmt.column_text(4));
    item.last_opened_utc = std::string(stmt.column_text(5));
    item.missing = !file_is_present(qcore::path_from_utf8(recorded_path));
    page.rows.push_back(std::move(item));
  }
  if (page.rows.size() > page_size) {
    page.rows.pop_back();
    page.has_more = true;
    const recent_project_row& last = page.rows.back();
    page.next_cursor = make_cursor(last.last_opened_utc, last.project_id);
  }
  return page_result::ok(std::move(page));
}

qcore::result<bool> recent_projects::remove(const std::string& project_id) {
  using bool_result = qcore::result<bool>;
  if (database_ == nullptr) {
    return bool_result::err(invalid_argument("storage is not available"));
  }
  if (project_id.empty()) {
    return bool_result::err(invalid_argument("project_id must not be empty"));
  }
  qcore::result<qcore::storage::statement> prepared =
      database_->prepare("DELETE FROM recent_projects WHERE project_id = ?1");
  if (!prepared.has_value()) {
    return bool_result::err(prepared.error());
  }
  qcore::storage::statement stmt = std::move(prepared).take_value();
  const qcore::result<void> bound = stmt.bind_text(1, project_id);
  if (!bound.has_value()) {
    return bool_result::err(bound.error());
  }
  const qcore::result<bool> stepped = stmt.step();
  if (!stepped.has_value()) {
    return bool_result::err(stepped.error());
  }
  // A delete of an unknown id is not an error: it changed nothing.
  return bool_result::ok(database_->changes() > 0);
}

}  // namespace qassimz::host_app
