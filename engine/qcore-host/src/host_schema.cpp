// The host's own database schema (Phase 06 Step 1, extended for the
// home screen's recent-project list).
//
// storage_runtime.cpp owns the storage stack — the open order, the
// journal wrapping, the failure classification. This file owns only
// the SQL that defines the host's tables. It is a translation unit of
// its own for one concrete reason: qcore-host is Windows-only, so a
// migration defined in storage_runtime.cpp can be exercised only by a
// Windows build, and a schema upgrade is exactly the change that has
// to be testable everywhere storage is. This file includes nothing but
// the public declaration and the storage value types, so
// apps/qassimz-host/tests compiles it directly on every platform —
// the same arrangement engine/qcore-host/tests uses for activation.cpp.
//
// The schema:
//   v1  host_meta(key, value)   start bookkeeping: start_count,
//                               last_start_utc, clean_shutdown.
//   v2  recent_projects(...)    the home screen's recent-project list.
//
// A new version is a new entry appended to the list. An existing entry
// is never edited: a database that already ran it would not run it
// again, so an edited step would leave every existing install on the
// old shape while new installs got the new one.
#include <cstdint>
#include <string>
#include <vector>

#include "qcore/host/storage_runtime.hpp"

namespace qcore::host {

std::vector<qcore::storage::migration> host_migrations() {
  return {
      qcore::storage::migration{
          1,
          {"CREATE TABLE host_meta (key TEXT PRIMARY KEY, value TEXT NOT "
           "NULL)"}},
      // v2: one row per project file the app has opened.
      //   project_id       the app's own identifier, opaque here.
      //   path             where the file was recorded. Internal to the
      //                    host: it never crosses the bridge, which
      //                    carries file_name only.
      //   file_name        the last path component, stored beside path so
      //                    the bridge never has to split a path.
      //   last_opened_utc  canonical ISO-8601 UTC
      //                    ("2026-12-11T21:34:32Z"). Fixed width, so the
      //                    list's ORDER BY on this TEXT column is
      //                    chronological order.
      // Both statements are IF NOT EXISTS. The migration step is
      // transactional and skipped when user_version is already 2, and
      // this guard keeps a re-run harmless in the one case that can
      // still reach it: a database restored from a backup taken after
      // the objects were created but before user_version was bumped.
      qcore::storage::migration{
          2,
          {"CREATE TABLE IF NOT EXISTS recent_projects ("
           "project_id TEXT PRIMARY KEY NOT NULL, "
           "name TEXT NOT NULL, "
           "file_name TEXT NOT NULL, "
           "format TEXT NOT NULL, "
           "path TEXT NOT NULL, "
           "last_opened_utc TEXT NOT NULL)",
           "CREATE INDEX IF NOT EXISTS recent_projects_last_opened "
           "ON recent_projects (last_opened_utc DESC, "
           "project_id DESC)"}},
  };
}

}  // namespace qcore::host
