// apps/qassimz-host — the bridge shapes of home.list_recent and
// home.remove_recent.
#include "recent_projects_bridge.hpp"

#include <cstdint>
#include <string>
#include <utility>

namespace qassimz::host_app {
namespace {

// The object a reply builds its list into: its own count first, then
// contiguous "0".."N-1" keys in page order. The count is a member of the
// list object, not a sibling of it (docs/ENGINE_API.md, "Lists in a bridge
// payload"), so a reader walks 0..recent_count-1 of the object it holds and
// never guesses where the list ends. Protocol v1 carries no arrays.
qcore::json::value::object_type make_entry_object(
    const recent_project_page& page) {
  qcore::json::value::object_type entries;
  entries.reserve(page.rows.size() + 1);
  entries.emplace_back(
      "recent_count",
      qcore::json::value::integer(
          static_cast<std::int64_t>(page.rows.size())));
  for (std::size_t index = 0; index < page.rows.size(); ++index) {
    const recent_project_row& row = page.rows[index];
    entries.emplace_back(
        std::to_string(index),
        qcore::json::value::object(
            {{"project_id", qcore::json::value::string(row.project_id)},
             {"name", qcore::json::value::string(row.name)},
             {"file_name", qcore::json::value::string(row.file_name)},
             {"format", qcore::json::value::string(row.format)},
             {"last_opened_utc",
              qcore::json::value::string(row.last_opened_utc)},
             {"missing", qcore::json::value::boolean(row.missing)}}));
  }
  return entries;
}

}  // namespace

bool read_list_recent_request(const qcore::json::value& payload,
                              list_recent_request& out) {
  if (!payload.is_object()) {
    return false;
  }
  const qcore::json::value::object_type& fields = payload.as_object();
  // "limit" is required; "cursor" may be omitted, and an omitted cursor
  // means the first page. Nothing else is part of the shape, so every
  // key is checked by name rather than by counting fields.
  if (fields.empty() || fields.size() > 2) {
    return false;
  }
  for (const auto& field : fields) {
    if (field.first != "limit" && field.first != "cursor") {
      return false;
    }
  }
  const qcore::json::value* const limit = payload.find("limit");
  if (limit == nullptr || !limit->is_integer()) {
    return false;
  }
  const qcore::result<std::int64_t> wanted = limit->as_integer();
  const std::int64_t max_limit =
      static_cast<std::int64_t>(recent_projects::kMaxListLimit);
  if (!wanted.has_value() || wanted.value() < 1 ||
      wanted.value() > max_limit) {
    return false;
  }
  std::string cursor;
  const qcore::json::value* const cursor_field = payload.find("cursor");
  if (cursor_field != nullptr) {
    if (!cursor_field->is_string() ||
        !recent_projects::is_valid_cursor(cursor_field->as_string())) {
      return false;
    }
    cursor = cursor_field->as_string();
  }
  out.cursor = std::move(cursor);
  out.limit = static_cast<std::size_t>(wanted.value());
  return true;
}

bool validate_list_recent_request(const qcore::json::value& payload) {
  list_recent_request ignored;
  return read_list_recent_request(payload, ignored);
}

bool read_remove_recent_request(const qcore::json::value& payload,
                                remove_recent_request& out) {
  if (!payload.is_object() || payload.as_object().size() != 1) {
    return false;
  }
  const qcore::json::value* const project_id = payload.find("project_id");
  if (project_id == nullptr || !project_id->is_string()) {
    return false;
  }
  if (project_id->as_string().empty()) {
    return false;
  }
  out.project_id = project_id->as_string();
  return true;
}

bool validate_remove_recent_request(const qcore::json::value& payload) {
  remove_recent_request ignored;
  return read_remove_recent_request(payload, ignored);
}

qcore::json::value make_list_recent_reply(const recent_project_page& page) {
  return qcore::json::value::object(
      {{"recent", qcore::json::value::object(make_entry_object(page))},
       {"next_cursor", qcore::json::value::string(page.next_cursor)},
       {"has_more", qcore::json::value::boolean(page.has_more)}});
}

qcore::json::value make_remove_recent_reply(bool removed) {
  return qcore::json::value::object(
      {{"removed", qcore::json::value::boolean(removed)}});
}

}  // namespace qassimz::host_app
