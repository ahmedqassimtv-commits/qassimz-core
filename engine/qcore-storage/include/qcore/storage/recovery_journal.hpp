// qcore::storage::recovery_journal — append-only intent journal for
// multi-step storage operations (Phase 05 PR 3).
//
// Before a multi-step mutation, the caller records begin(op, detail) and
// flushes; after the mutation completes it records complete(op). On the
// next start, pending() lists operations that began but never completed —
// the caller finishes or rolls them back. Each record is one text line
// (`v2|B|<op>|<detail>|<crc32>` / `v2|C|<op>||<crc32>`), flushed to
// durable storage before the call returns. A torn final line (crash
// mid-append) is truncated by open() before any append can glue onto it,
// and truncated()/torn_tail() remain true so the caller knows recovery
// occurred (STO-04). A corrupt complete line (including a CRC mismatch)
// quarantines the corrupt journal file beside the path and fails open()
// with kStorageJournalCorrupt so the caller is notified while a subsequent
// open() can recover cleanly (STO-04). If an append fails mid-write, the
// journal is marked needing repair and safely reinitializes via atomic
// compaction before the next append (STO-01).
//
// Pure C++20 public header.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include "qcore/result.hpp"

namespace qcore::storage {

namespace detail {
class io_backend;
}  // namespace detail

struct journal_pending_op {
  std::string op;
  std::string detail;
};

class recovery_journal {
 public:
  // Opens (creating if absent) and parses the journal at `path`. A torn
  // final line is truncated and reported via truncated()/torn_tail();
  // corrupt complete lines quarantine the file and fail with
  // kStorageJournalCorrupt.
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

  // True when open() detected and truncated a torn final line.
  bool torn_tail() const noexcept { return torn_tail_; }
  bool truncated() const noexcept { return torn_tail_; }

  // True after a failed append until compact() or a subsequent append
  // safely rewrites the journal file.
  bool needs_repair() const noexcept { return needs_repair_; }

  // Records + flushes a begin marker. `op` must be non-empty and contain
  // no '|' or newline; `detail` is escaped by the journal.
  qcore::result<void> begin(const std::string& op,
                            const std::string& detail);
  // Records + flushes a completion marker for the oldest pending `op`.
  qcore::result<void> complete(const std::string& op);

  // Rewrites the journal with only the pending begin records (atomic
  // replace), dropping completed history and clearing repair state.
  qcore::result<void> compact();

 private:
  friend qcore::result<recovery_journal> open_journal_with_backend(
      detail::io_backend& backend, const std::filesystem::path& path);

  recovery_journal(std::filesystem::path path,
                   std::vector<journal_pending_op> pending, bool torn_tail,
                   detail::io_backend* backend);

  detail::io_backend& backend() const noexcept;
  qcore::result<void> append_line(const std::string& line);

  std::filesystem::path path_;
  std::vector<journal_pending_op> pending_;
  bool torn_tail_ = false;
  bool needs_repair_ = false;
  detail::io_backend* backend_ = nullptr;
};

namespace detail {

// Test seam: opens a recovery_journal backed by an explicit io_backend.
qcore::result<recovery_journal> open_journal_with_backend(
    io_backend& backend, const std::filesystem::path& path);

}  // namespace detail

}  // namespace qcore::storage
