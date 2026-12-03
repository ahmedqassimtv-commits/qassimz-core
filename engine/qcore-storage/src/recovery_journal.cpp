// qcore::storage::recovery_journal implementation (Phase 05 PR 3).
#include "qcore/storage/recovery_journal.hpp"

#include <fstream>
#include <sstream>

#include "io_backend.hpp"
#include "qcore/error.hpp"
#include "qcore/storage/atomic_file.hpp"
#include "qcore/storage/errors.hpp"

namespace qcore::storage {
namespace {

qcore::error journal_error(int code, const std::string& message) {
  return qcore::error{code, message, "storage.journal"};
}

std::string escape_detail(const std::string& detail) {
  std::string out;
  out.reserve(detail.size());
  for (const char c : detail) {
    if (c == '\\') {
      out += "\\\\";
    } else if (c == '|') {
      out += "\\|";
    } else if (c == '\n') {
      out += "\\n";
    } else if (c == '\r') {
      out += "\\r";
    } else {
      out.push_back(c);
    }
  }
  return out;
}

qcore::result<std::string> unescape_detail(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] != '\\') {
      out.push_back(text[i]);
      continue;
    }
    if (i + 1 >= text.size()) {
      return qcore::result<std::string>::err(journal_error(
          errors::kStorageJournalCorrupt, "dangling escape in journal"));
    }
    const char next = text[++i];
    if (next == '\\') {
      out.push_back('\\');
    } else if (next == '|') {
      out.push_back('|');
    } else if (next == 'n') {
      out.push_back('\n');
    } else if (next == 'r') {
      out.push_back('\r');
    } else {
      return qcore::result<std::string>::err(journal_error(
          errors::kStorageJournalCorrupt, "unknown escape in journal"));
    }
  }
  return qcore::result<std::string>::ok(std::move(out));
}

bool valid_op_name(const std::string& op) {
  if (op.empty()) {
    return false;
  }
  for (const char c : op) {
    if (c == '|' || c == '\n' || c == '\r') {
      return false;
    }
  }
  return true;
}

// CRC-32 (IEEE) over the record prefix, stored as 8 hex digits. A bit
// flip inside a complete line is detected at parse time instead of
// reaching recovery as truth.
std::uint32_t crc32(const std::string& text) {
  std::uint32_t crc = 0xFFFFFFFFU;
  for (const unsigned char byte : text) {
    crc ^= byte;
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1U) ^ (0xEDB88320U & (0U - (crc & 1U)));
    }
  }
  return crc ^ 0xFFFFFFFFU;
}

std::string crc_hex(const std::string& text) {
  static constexpr char kHex[] = "0123456789abcdef";
  const std::uint32_t crc = crc32(text);
  std::string out;
  for (int shift = 28; shift >= 0; shift -= 4) {
    out.push_back(kHex[(crc >> static_cast<unsigned>(shift)) & 0xFU]);
  }
  return out;
}

std::string make_line(const std::string& kind, const std::string& op,
                      const std::string& detail) {
  const std::string prefix = "v2|" + kind + "|" + op + "|" + escape_detail(detail);
  return prefix + "|" + crc_hex(prefix) + "\n";
}

struct parsed_journal {
  std::vector<journal_pending_op> pending;
  bool torn_tail = false;
  std::size_t valid_bytes = 0;
  // True when every record used the legacy v1 format (no CRC). open()
  // rewrites such a file to v2 before returning, so appends never mix
  // format versions in one file.
  bool legacy_v1 = false;
};

qcore::result<parsed_journal> parse_journal_text(const std::string& text) {
  parsed_journal parsed;
  bool saw_v1 = false;
  bool saw_v2 = false;
  std::size_t pos = 0;
  while (pos < text.size()) {
    const std::size_t newline = text.find('\n', pos);
    if (newline == std::string::npos) {
      // No terminator: a crash interrupted this append. Tolerate only a
      // non-empty tail as torn; everything before it is already parsed.
      parsed.torn_tail = true;
      break;
    }
    std::string line = text.substr(pos, newline - pos);
    pos = newline + 1;
    parsed.valid_bytes = pos;
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (line.empty()) {
      continue;
    }
    // Formats:
    //   v2|B|<op>|<escaped detail>|<crc32hex>  or  v2|C|<op>||<crc>
    //   v1|B|<op>|<escaped detail>            or  v1|C|<op>|  (legacy,
    //   no CRC — accepted read-only so a journal written before an
    //   upgrade still recovers; open() rewrites it to v2. A file mixing
    //   v1 and v2 records is corrupt: no writer produces one.)
    std::string body;
    if (line.rfind("v1|", 0) == 0) {
      if (saw_v2) {
        return qcore::result<parsed_journal>::err(journal_error(
            errors::kStorageJournalCorrupt,
            "mixed journal format versions"));
      }
      saw_v1 = true;
      body = line;
    } else {
      if (saw_v1) {
        return qcore::result<parsed_journal>::err(journal_error(
            errors::kStorageJournalCorrupt,
            "mixed journal format versions"));
      }
      saw_v2 = true;
      const std::size_t plast = line.rfind('|');
      if (plast == std::string::npos ||
          crc_hex(line.substr(0, plast)) != line.substr(plast + 1)) {
        return qcore::result<parsed_journal>::err(journal_error(
            errors::kStorageJournalCorrupt, "journal line CRC mismatch"));
      }
      body = line.substr(0, plast);
    }
    const std::size_t p1 = body.find('|');
    const std::size_t p2 =
        p1 == std::string::npos ? p1 : body.find('|', p1 + 1);
    const std::size_t p3 =
        p2 == std::string::npos ? p2 : body.find('|', p2 + 1);
    if (p1 == std::string::npos || p2 == std::string::npos ||
        p3 == std::string::npos ||
        (body.substr(0, p1) != "v2" && body.substr(0, p1) != "v1")) {
      return qcore::result<parsed_journal>::err(journal_error(
          errors::kStorageJournalCorrupt, "malformed journal line"));
    }
    const std::string kind = body.substr(p1 + 1, p2 - p1 - 1);
    const std::string op = body.substr(p2 + 1, p3 - p2 - 1);
    const std::string detail = body.substr(p3 + 1);
    if (!valid_op_name(op)) {
      return qcore::result<parsed_journal>::err(journal_error(
          errors::kStorageJournalCorrupt, "invalid op in journal line"));
    }
    if (kind == "B") {
      auto unescaped = unescape_detail(detail);
      if (!unescaped.has_value()) {
        return qcore::result<parsed_journal>::err(unescaped.error());
      }
      parsed.pending.push_back(
          journal_pending_op{op, std::move(unescaped).take_value()});
    } else if (kind == "C") {
      bool matched = false;
      for (auto it = parsed.pending.begin(); it != parsed.pending.end();
           ++it) {
        if (it->op == op) {
          parsed.pending.erase(it);
          matched = true;
          break;
        }
      }
      if (!matched) {
        return qcore::result<parsed_journal>::err(journal_error(
            errors::kStorageJournalCorrupt,
            "completion without begin in journal"));
      }
    } else {
      return qcore::result<parsed_journal>::err(journal_error(
          errors::kStorageJournalCorrupt, "unknown journal record kind"));
    }
  }
  parsed.legacy_v1 = saw_v1;
  return qcore::result<parsed_journal>::ok(std::move(parsed));
}

std::string serialize_pending(const std::vector<journal_pending_op>& pending) {
  std::string out;
  for (const auto& op : pending) {
    out += make_line("B", op.op, op.detail);
  }
  return out;
}

}  // namespace

recovery_journal::recovery_journal(std::filesystem::path path,
                                   std::vector<journal_pending_op> pending,
                                   bool torn_tail)
    : path_(std::move(path)),
      pending_(std::move(pending)),
      torn_tail_(torn_tail) {}

qcore::result<recovery_journal> recovery_journal::open(
    const std::filesystem::path& path) {
  std::string text;
  std::error_code ec;
  if (std::filesystem::exists(path, ec)) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
      return qcore::result<recovery_journal>::err(journal_error(
          errors::kStorageIoFailed, "cannot read journal file"));
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    text = buffer.str();
  } else {
    // Create the file so later appends have a target; parent must exist.
    auto created = detail::default_io_backend().open_append(path);
    if (!created.has_value()) {
      return qcore::result<recovery_journal>::err(created.error());
    }
    auto handle = std::move(created).take_value();
    (void)detail::default_io_backend().close(handle);
  }
  auto parsed = parse_journal_text(text);
  if (!parsed.has_value()) {
    return qcore::result<recovery_journal>::err(parsed.error());
  }
  auto value = std::move(parsed).take_value();
  if (value.torn_tail) {
    // Cut the torn bytes now: a later append would otherwise glue onto
    // them, silently swallowing the new record and polluting the torn
    // record's detail while the journal reports itself healthy.
    // The handle must be read/write, not append: SetEndOfFile on a
    // FILE_APPEND_DATA-only handle fails with ERROR_ACCESS_DENIED
    // (run #88 — same handle-access family as the LockFileEx failure).
    auto& backend = detail::default_io_backend();
    auto opened = backend.open_read_write(path);
    if (!opened.has_value()) {
      return qcore::result<recovery_journal>::err(opened.error());
    }
    auto handle = std::move(opened).take_value();
    // Truncate and flush are separate failure points with separate
    // errors: without the flush, a crash could resurrect the pre-cut
    // size and the torn bytes with it — the same bug, after a crash.
    auto truncated = backend.truncate(handle, value.valid_bytes);
    if (!truncated.has_value()) {
      (void)backend.close(handle);
      return qcore::result<recovery_journal>::err(truncated.error());
    }
    auto flushed = backend.flush(handle);
    (void)backend.close(handle);
    if (!flushed.has_value()) {
      return qcore::result<recovery_journal>::err(flushed.error());
    }
    value.torn_tail = false;
  }
  if (value.legacy_v1) {
    // Upgrade in place: rewrite pending ops in v2 (atomic) so the file
    // is single-version before any append. Failing here fails open()
    // closed rather than appending v2 records to a v1 file.
    const std::string upgraded_text = serialize_pending(value.pending);
    auto written = write_file_atomic(
        path, {reinterpret_cast<const std::uint8_t*>(upgraded_text.data()),
               upgraded_text.size()});
    if (!written.has_value()) {
      return qcore::result<recovery_journal>::err(written.error());
    }
  }
  return qcore::result<recovery_journal>::ok(
      recovery_journal(path, std::move(value.pending), value.torn_tail));
}

qcore::result<void> recovery_journal::append_line(const std::string& line) {
  auto& backend = detail::default_io_backend();
  auto opened = backend.open_append(path_);
  if (!opened.has_value()) {
    return qcore::result<void>::err(opened.error());
  }
  auto handle = std::move(opened).take_value();
  auto written = backend.write_all(
      handle, {reinterpret_cast<const std::uint8_t*>(line.data()),
               line.size()});
  if (written.has_value()) {
    written = backend.flush(handle);
  }
  (void)backend.close(handle);
  return written;
}

qcore::result<void> recovery_journal::begin(const std::string& op,
                                            const std::string& detail) {
  if (!valid_op_name(op)) {
    return qcore::result<void>::err(journal_error(
        qcore::errors::kInvalidArgument, "invalid journal op name"));
  }
  auto appended = append_line(make_line("B", op, detail));
  if (!appended.has_value()) {
    return appended;
  }
  pending_.push_back(journal_pending_op{op, detail});
  return qcore::result<void>::ok();
}

qcore::result<void> recovery_journal::complete(const std::string& op) {
  bool known = false;
  for (const auto& pending_op : pending_) {
    if (pending_op.op == op) {
      known = true;
      break;
    }
  }
  if (!known) {
    return qcore::result<void>::err(journal_error(
        qcore::errors::kInvalidArgument,
        "complete() for an op that never began"));
  }
  auto appended = append_line(make_line("C", op, ""));
  if (!appended.has_value()) {
    return appended;
  }
  for (auto it = pending_.begin(); it != pending_.end(); ++it) {
    if (it->op == op) {
      pending_.erase(it);
      break;
    }
  }
  return qcore::result<void>::ok();
}

qcore::result<void> recovery_journal::compact() {
  const std::string text = serialize_pending(pending_);
  auto written = write_file_atomic(
      path_, {reinterpret_cast<const std::uint8_t*>(text.data()),
              text.size()});
  if (!written.has_value()) {
    return written;
  }
  torn_tail_ = false;
  return qcore::result<void>::ok();
}

}  // namespace qcore::storage
