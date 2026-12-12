// apps/qassimz-host — the home screen's recent-project list: the
// storage side of the home.list_recent and home.remove_recent bridge
// types.
//
// Portable: it depends on qcore-storage's database and nothing Win32,
// so the app's test target exercises it on every platform.
//
// Contract:
//   * One row per project file, keyed by project_id (the app's own
//     identifier, opaque to this class).
//   * Rows are ordered newest first by last_opened_utc, then by
//     project_id, so the order is total and a page boundary is stable
//     even when two projects were opened in the same second.
//   * A cursor is "<last_opened_utc>|<project_id>" of the last row the
//     caller received. It carries its own key instead of pointing at a
//     row, so removing that project between two pages does not lose the
//     rest of the list.
//   * The recorded path never leaves this class. Callers receive
//     file_name, the last path component, and nothing else.
#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

#include "qcore/result.hpp"

namespace qcore::storage {
class database;
}  // namespace qcore::storage

namespace qassimz::host_app {

// One row as the UI receives it.
struct recent_project_row {
  std::string project_id;
  std::string name;
  std::string file_name;
  std::string format;
  std::string last_opened_utc;
  // The recorded path is not confirmed present now. A status check that
  // failed counts as missing: the UI's answer to "missing" is to offer
  // locating the file, which is the safe answer when the check could
  // not run at all.
  bool missing = false;
};

// One page of the list. has_more says at least one more row exists;
// next_cursor is then the cursor for the next page, and empty otherwise.
struct recent_project_page {
  std::vector<recent_project_row> rows;
  std::string next_cursor;
  bool has_more = false;
};

// What the app records when a project file is opened.
struct recent_project_entry {
  std::string project_id;
  std::string name;
  std::string format;
  // The project file. Only its file name reaches the list.
  std::filesystem::path path;
  // Canonical ISO-8601 UTC, "YYYY-MM-DDTHH:MM:SSZ". Validated, because
  // the list's ordering is this text's ordering: a stamp of another
  // shape would sort by accident instead of by time.
  std::string last_opened_utc;
};

class recent_projects {
 public:
  // The largest page a caller may ask for. The bridge's validator
  // refuses anything above it rather than serving fewer rows than the
  // caller asked for.
  static constexpr std::size_t kMaxListLimit = 100;

  // `database` must outlive this object. nullptr (storage disabled) is
  // refused by every call with kInvalidArgument, never dereferenced.
  explicit recent_projects(qcore::storage::database* database) noexcept;

  // Inserts the row for entry.project_id, or replaces it when it is
  // already there: opening the same project again moves it to the top
  // instead of duplicating it.
  qcore::result<void> record(const recent_project_entry& entry);

  // Reads one page, newest first. An empty cursor starts at the top;
  // otherwise it must be a cursor this class produced. `limit` is
  // clamped to [1, kMaxListLimit].
  qcore::result<recent_project_page> list(const std::string& cursor,
                                          std::size_t limit) const;

  // Removes one row. false means the id was not there, which is not an
  // error: the caller asked for the same end state either way.
  qcore::result<bool> remove(const std::string& project_id);

  // A cursor split into the two columns it carries. One value rather than two
  // same-typed out-parameters, so a call site cannot swap them by accident.
  struct cursor_parts {
    std::string last_opened_utc;
    std::string project_id;
  };

  // True when `cursor` is empty or has the shape make_cursor produces.
  // The bridge's payload validator calls this, so a malformed cursor is
  // a bad_payload before any SQL runs.
  [[nodiscard]] static bool is_valid_cursor(const std::string& cursor);

  [[nodiscard]] static std::string make_cursor(
      const std::string& last_opened_utc, const std::string& project_id);

  // Splits a cursor, or returns the malformed-cursor error the list path
  // reports. A result rather than a bool plus two out-parameters.
  [[nodiscard]] static qcore::result<cursor_parts> parse_cursor(
      const std::string& cursor);

 private:
  qcore::storage::database* database_;
};

}  // namespace qassimz::host_app
