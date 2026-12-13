// apps/qassimz-host — the bridge shapes of home.list_recent and
// home.remove_recent, exactly as the UI contract defines them.
//
// Pure qcore-json: no storage and no Win32, so the shapes are testable
// without a database and the app's test target builds them on every
// platform.
//
//   home.list_recent request:   {"cursor": "", "limit": 20}
//                               ("cursor" may be omitted: first page)
//   home.list_recent reply:     {"recent": {"recent_count": N,
//                                          "0": {...}, "1": {...}},
//                                "next_cursor": "", "has_more": false}
//   home.remove_recent request: {"project_id": "..."}
//   home.remove_recent reply:   {"removed": true|false}
//
// "recent" is one object holding its own count and contiguous "0".."N-1"
// keys, never an array: protocol v1 carries no arrays (docs/ENGINE_API.md,
// "Lists in a bridge payload"), and every list a payload carries uses this
// shape - the count is a member of the list object, so a reader walks
// 0..recent_count-1 of the object it holds.
// Each entry carries project_id, name, file_name, format,
// last_opened_utc and missing — no path, ever.
#pragma once

#include <cstddef>
#include <string>

#include "qcore/json/json.hpp"

#include "recent_projects.hpp"

namespace qassimz::host_app {

struct list_recent_request {
  // Empty starts at the newest row. An absent "cursor" field reads as
  // empty: the first page.
  std::string cursor;
  std::size_t limit = 20;
};

struct remove_recent_request {
  std::string project_id;
};

// Reads a request payload. False when the payload is not the documented
// shape: "limit" present and an integer in [1, kMaxListLimit], "cursor"
// absent or a string this app produced, and no other field. An absent
// cursor means the first page — a page that leaves the field out gets
// the first page rather than a refusal. The bridge validator is this
// same check, so a request the handler cannot serve is refused as
// bad_payload before it runs.
[[nodiscard]] bool read_list_recent_request(const qcore::json::value& payload,
                                            list_recent_request& out);
[[nodiscard]] bool validate_list_recent_request(
    const qcore::json::value& payload);

// Same contract for {"project_id": "..."}: exactly one field, a
// non-empty string.
[[nodiscard]] bool read_remove_recent_request(
    const qcore::json::value& payload, remove_recent_request& out);
[[nodiscard]] bool validate_remove_recent_request(
    const qcore::json::value& payload);

// Reply builders. file_name is the only path-derived value in a reply.
[[nodiscard]] qcore::json::value make_list_recent_reply(
    const recent_project_page& page);
[[nodiscard]] qcore::json::value make_remove_recent_reply(bool removed);

}  // namespace qassimz::host_app
