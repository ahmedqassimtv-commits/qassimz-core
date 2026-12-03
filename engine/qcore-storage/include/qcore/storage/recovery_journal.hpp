// qcore::storage::recovery_journal — append-only intent journal for
// multi-step storage operations (Phase 05 PR 3).
//
// Before a multi-step mutation, the caller records begin(op, detail) and
// flushes; after the mutation completes it records complete(op). On the
// next start, pending() lists operations that began but never completed —
// the caller finishes or rolls them back. Each record is one text line
// (`v2|B|<op>|<detail>|<crc32>` / `v2|C|<op>||<crc32>`), flushed to
// durable storage before the call returns. A torn final line (crash
// mid-append) is truncated by open() before any append can glue onto it;
// a corrupt complete line (including a CRC mismatch) fails open() with
// kStorageJournalCorrupt (fail-closed: the caller decides recovery).
// Format-version policy: legacy v1 files (no CRC) are accepted read-only
// and rewritten to v2 by open(), so a journal written before an upgrade
// still recovers instead of failing closed and losing the recovery data
// it exists to preserve; a file mixing versions is corrupt. Any future
// format bump must keep accepting the previous version the same way.
//
// Pure C++20 public header.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "qcore/result.hpp"

namespace qcore::storage {

struct journal_pending_op {
  std::string op;
  std::string detail;
};

class recovery_journal {
 public:
  // Opens (creating if absent) and parses the journal at `path`. A torn
  // final line is tolerated; corrupt complete lines fail the open.
  static qcore::result<recovery_journal> open(
      const std::filesystem::path& path);

  ~recovery_journal() = default;

  recovery_journal(const recovery_journal&) = delete;
  recovery_journal& operator=(const recovery_journal&) = delete;
  recovery_journal(recovery_journal&&) noexcept = default;
  recovery_journal& operator=(recovery_journal&&) noexcept = default;

  // Operations begun but not completed, in begin order.
  const std::vector<journal_pending_op>& pending() const noexcept {
    return pending_;
  }

  // True when the file ended mid-record (a crash interrupted an append).
  bool torn_tail() const noexcept { return torn_tail_; }

  // Records + flushes a begin marker. `op` must be non-empty and contain
  // no '|' or newline; `detail` is escaped by the journal.
  qcore::result<void> begin(const std::string& op,
                            const std::string& detail);
  // Records + flushes a completion marker for the oldest pending `op`.
  qcore::result<void> complete(const std::string& op);

  // Rewrites the journal with only the pending begin records (atomic
  // replace), dropping completed history.
  qcore::result<void> compact();

 private:
  recovery_journal(std::filesystem::path path,
                   std::vector<journal_pending_op> pending, bool torn_tail);

  qcore::result<void> append_line(const std::string& line);

  std::filesystem::path path_;
  std::vector<journal_pending_op> pending_;
  bool torn_tail_ = false;
};

}  // namespace qcore::storage
