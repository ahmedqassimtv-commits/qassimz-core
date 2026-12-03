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

struct parsed_journal {
  std::vector<journal_pending_op> pending;
  bool torn_tail = false;
};

qcore::result<parsed_journal> parse_journal_text(const std::string& text) {
  parsed_journal parsed;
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
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    if (line.empty()) {
      continue;
    }
    // Format: v1|B|<op>|<escaped detail>  or  v1|C|<op>|
    const std::size_t p1 = line.find('|');
    const std::size_t p2 =
        p1 == std::string::npos ? p1 : line.find('|', p1 + 1);
    const std::size_t p3 =
        p2 == std::string::npos ? p2 : line.find('|', p2 + 1);
    if (p1 == std::string::npos || p2 == std::string::npos ||
        p3 == std::string::npos || line.substr(0, p1) != "v1") {
      return qcore::result<parsed_journal>::err(journal_error(
          errors::kStorageJournalCorrupt, "malformed journal line"));
    }
    const std::string kind = line.substr(p1 + 1, p2 - p1 - 1);
    const std::string op = line.substr(p2 + 1, p3 - p2 - 1);
    const std::string detail = line.substr(p3 + 1);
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
  return qcore::result<parsed_journal>::ok(std::move(parsed));
}

std::string serialize_pending(const std::vector<journal_pending_op>& pending) {
  std::string out;
  for (const auto& op : pending) {
    out += "v1|B|" + op.op + "|" + escape_detail(op.detail) + "\n";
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
  auto appended = append_line("v1|B|" + op + "|" + escape_detail(detail) +
                              "\n");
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
  auto appended = append_line("v1|C|" + op + "|\n");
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
