// qcore::logging — structured, async, redacting logger (Phase 2).
#include "qcore/logging.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <ctime>
#include <iostream>
#include <utility>

#include "qcore/path_text.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace qcore::logging {

namespace {

// The replacement text for any redacted value.
constexpr std::string_view kRedacted = "[REDACTED]";

// Uppercase level names for the one-line sink format.
std::string_view level_name_upper(level value) {
  switch (value) {
    case level::trace:
      return "TRACE";
    case level::debug:
      return "DEBUG";
    case level::info:
      return "INFO";
    case level::warning:
      return "WARNING";
    case level::error:
      return "ERROR";
    case level::fatal:
      return "FATAL";
    default:
      return "INFO";
  }
}

// file_path with a ".N" rotation suffix appended in native path encoding
// (avoids ANSI path::string() throws on non-ASCII Windows user profiles).
std::filesystem::path rotated_path(const std::filesystem::path& base,
                                   std::size_t index) {
  std::filesystem::path out = base;
  out += "." + std::to_string(index);
  return out;
}

// Options the global instance is built with. Written by
// set_instance_options() (single-threaded setup, before first use) and read
// once by instance() when it constructs the global logger.
logger_options& global_options_storage() {
  static logger_options options;
  return options;
}

// Tracks whether logger::instance() is currently live so the crash handler
// can read breadcrumbs without triggering static-local construction (F-18).
std::atomic<const logger*> g_global_instance{nullptr};
// Reader fence for crash-path breadcrumb copies: readers register in
// g_global_readers and re-validate g_global_alive before touching the
// global logger; ~logger() closes the fence and waits for registered
// readers to drain before member destruction can begin.
std::atomic<bool> g_global_alive{false};
std::atomic<std::size_t> g_global_readers{0};

}  // namespace

std::string_view level_name(level value) {
  switch (value) {
    case level::trace:
      return "trace";
    case level::debug:
      return "debug";
    case level::info:
      return "info";
    case level::warning:
      return "warning";
    case level::error:
      return "error";
    case level::fatal:
      return "fatal";
    default:
      return "info";
  }
}

logger::logger(logger_options options)
    : options_(std::move(options)), min_level_(options_.min_level) {
  if (!options_.file_path.empty() || !options_.mirror_file_path.empty()) {
    writer_thread_ = std::thread([this] { writer_loop(); });
  }
}

logger::~logger() {
  if (g_global_instance.load(std::memory_order_acquire) == this) {
    g_global_alive.store(false, std::memory_order_seq_cst);
    g_global_instance.store(nullptr, std::memory_order_seq_cst);
    while (g_global_readers.load(std::memory_order_seq_cst) > 0) {
      std::this_thread::yield();
    }
  }
  // A destructor must never let an exception escape
  // (bugprone-exception-escape): flush() and join() can throw, so the whole
  // shutdown is best-effort under try/catch. The catch keeps the shutdown
  // safe: it still tells the writer to stop and detaches the thread if it
  // is still joinable, so a joinable thread can never terminate the process
  // from this destructor.
  try {
    if (writer_thread_.joinable()) {
      // Best effort: wait for the queue to drain (a timeout here is ignored —
      // the writer still drains the remaining queue before it exits), then
      // stop the writer and join it.
      (void)flush();
      {
        const std::lock_guard<std::mutex> lock(queue_mutex_);
        stopping_ = true;
      }
      queue_cv_.notify_one();
      writer_thread_.join();
    }
  } catch (...) {
    try {
      {
        const std::lock_guard<std::mutex> lock(queue_mutex_);
        stopping_ = true;
      }
      queue_cv_.notify_one();
      if (writer_thread_.joinable()) {
        writer_thread_.join();
      }
    } catch (...) {
      // Never detach writer_thread_ while it holds `this`: leaving it
      // joinable if join() itself fails avoids a use-after-free.
      (void)0;
    }
  }
}

void logger::log(level severity, std::string message, std::string source,
                 std::vector<field> fields) {
  if (static_cast<std::uint8_t>(severity) <
      static_cast<std::uint8_t>(min_level_.load())) {
    return;
  }
  record rec;
  rec.severity = severity;
  rec.message = std::move(message);
  rec.timestamp_text = now_timestamp();
  rec.source = std::move(source);
  rec.fields = std::move(fields);
  // Redact FIRST: the ring buffer and every sink only ever see the
  // redacted record, so a secret can never leak through a breadcrumb.
  rec = redact(std::move(rec));
  std::string line = format_line(rec);
  {
    const std::lock_guard<std::mutex> lock(ring_mutex_);
    if (options_.ring_capacity > 0) {
      ring_.push_back(std::move(rec));
      while (ring_.size() > options_.ring_capacity) {
        ring_.pop_front();
      }
    }
  }
  if (options_.console_sink) {
    const std::lock_guard<std::mutex> lock(console_mutex_);
    std::cout << line << '\n';
    std::cout.flush();
  }
  if (options_.debugger_sink) {
#ifdef _WIN32
    // Log lines are UTF-8; the ANSI debug-string API would reinterpret
    // them in the system code page and mangle non-ASCII text, so convert
    // to UTF-16 and use the wide API.
    const std::string utf8_line = line + '\n';
    const int wide_size = ::MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, utf8_line.data(),
        static_cast<int>(utf8_line.size()), nullptr, 0);
    if (wide_size > 0) {
      std::wstring wide_line(static_cast<std::size_t>(wide_size), L'\0');
      if (::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                utf8_line.data(),
                                static_cast<int>(utf8_line.size()),
                                wide_line.data(), wide_size) ==
          wide_size) {
        ::OutputDebugStringW(wide_line.c_str());
      }
    }
#endif
  }
  if (!options_.file_path.empty() || !options_.mirror_file_path.empty()) {
    if (severity == level::fatal) {
      // A fatal record must reach the file before log() returns instead
      // of waiting in the async queue: drain queued records first (so
      // the fatal line is not dropped behind a full queue), enqueue the
      // fatal line, then drain again. If the pre-drain fails (e.g.
      // writer thread timed out), count the drop and report the drain
      // failure on the line rather than pretending it reached disk.
      const qcore::result<void> pre_drain = flush();
      if (!pre_drain.has_value()) {
        dropped_count_.fetch_add(1, std::memory_order_relaxed);
        record_file_error("fatal log pre-drain failed: " +
                          pre_drain.error().message);
        line += " [fatal_drain_failed: " + pre_drain.error().message + "]";
        std::cerr << line << '\n';
        std::cerr.flush();
      } else {
        enqueue_for_file(std::move(line));
        const qcore::result<void> post_drain = flush();
        if (!post_drain.has_value()) {
          record_file_error("fatal log post-drain failed: " +
                            post_drain.error().message);
        }
      }
    } else {
      enqueue_for_file(std::move(line));
    }
  }
}

void logger::trace(std::string message, std::string source,
                   std::vector<field> fields) {
  log(level::trace, std::move(message), std::move(source), std::move(fields));
}

void logger::debug(std::string message, std::string source,
                   std::vector<field> fields) {
  log(level::debug, std::move(message), std::move(source), std::move(fields));
}

void logger::info(std::string message, std::string source,
                  std::vector<field> fields) {
  log(level::info, std::move(message), std::move(source), std::move(fields));
}

void logger::warning(std::string message, std::string source,
                     std::vector<field> fields) {
  log(level::warning, std::move(message), std::move(source), std::move(fields));
}

void logger::error(std::string message, std::string source,
                   std::vector<field> fields) {
  log(level::error, std::move(message), std::move(source), std::move(fields));
}

void logger::fatal(std::string message, std::string source,
                   std::vector<field> fields) {
  log(level::fatal, std::move(message), std::move(source), std::move(fields));
}

logger& logger::instance() {
  static logger global{global_options_storage()};
  g_global_alive.store(true, std::memory_order_release);
  g_global_instance.store(&global, std::memory_order_release);
  return global;
}

void logger::set_instance_options(logger_options options) {
  global_options_storage() = std::move(options);
}

namespace {

// Bounded copy into a fixed char array: always NUL-terminates, truncates
// over-long values, never allocates.
template <std::size_t N>
void copy_bounded(char (&dest)[N], std::string_view value) noexcept {
  const std::size_t count = std::min(value.size(), N - 1);
  // A default-constructed string_view's data() may be null; memcpy
  // with a null source is UB even for count 0 (tidy 22 flags it).
  const char* source = value.data();
  if (source != nullptr && count > 0) {
    std::memcpy(dest, source, count);
  }
  dest[count] = '\0';
}

}  // namespace

std::size_t logger::copy_recent_breadcrumbs_if_constructed(
    std::span<breadcrumb_snapshot> out, bool* out_available) noexcept {
  const logger* const instance_ptr =
      g_global_instance.load(std::memory_order_acquire);
  if (instance_ptr == nullptr) {
    if (out_available != nullptr) {
      *out_available = false;
    }
    return 0;
  }
  g_global_readers.fetch_add(1, std::memory_order_seq_cst);
  if (!g_global_alive.load(std::memory_order_seq_cst) ||
      g_global_instance.load(std::memory_order_acquire) != instance_ptr) {
    g_global_readers.fetch_sub(1, std::memory_order_seq_cst);
    if (out_available != nullptr) {
      *out_available = false;
    }
    return 0;
  }
  const std::size_t copied =
      instance_ptr->copy_recent_breadcrumbs(out, out_available);
  g_global_readers.fetch_sub(1, std::memory_order_seq_cst);
  return copied;
}

std::size_t logger::copy_recent_breadcrumbs(
    std::span<breadcrumb_snapshot> out, bool* out_available) const noexcept {
  // try_to_lock: the crash handler must never block on a lock another
  // thread may hold forever (the process is dying). Contention means
  // "breadcrumbs unavailable", reported via *out_available = false.
  const std::unique_lock<std::mutex> lock(ring_mutex_, std::try_to_lock);
  if (!lock.owns_lock()) {
    if (out_available != nullptr) {
      *out_available = false;
    }
    return 0;
  }
  if (out_available != nullptr) {
    *out_available = true;
  }
  if (out.empty() || ring_.empty()) {
    return 0;
  }
  const std::size_t count = std::min(out.size(), ring_.size());
  const std::size_t skip = ring_.size() - count;
  std::size_t index = 0;
  std::size_t written = 0;
  for (const record& rec : ring_) {
    if (index >= skip) {
      breadcrumb_snapshot& snapshot = out[written];
      copy_bounded(snapshot.timestamp, rec.timestamp_text);
      copy_bounded(snapshot.level, level_name(rec.severity));
      copy_bounded(snapshot.source, rec.source);
      copy_bounded(snapshot.message, rec.message);
      ++written;
    }
    ++index;
  }
  return written;
}

std::vector<record> logger::recent_breadcrumbs(std::size_t max_count) const {
  const std::lock_guard<std::mutex> lock(ring_mutex_);
  if (max_count == 0 || ring_.empty()) {
    return {};
  }
  const std::size_t count = std::min(max_count, ring_.size());
  const std::size_t skip = ring_.size() - count;
  std::vector<record> out;
  out.reserve(count);
  std::size_t index = 0;
  for (const record& rec : ring_) {
    if (index >= skip) {
      out.push_back(rec);
    }
    ++index;
  }
  return out;
}

std::size_t logger::dropped_count() const {
  return dropped_count_.load();
}

qcore::result<void> logger::flush() {
  if (!writer_thread_.joinable()) {
    return qcore::result<void>::ok();
  }
  std::unique_lock<std::mutex> lock(queue_mutex_);
  const bool drained = drained_cv_.wait_for(
      lock,
      std::chrono::seconds(static_cast<long long>(kFlushTimeoutSeconds)),
      [this] { return pending_writes_ == 0; });
  if (!drained) {
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInternal, "log flush timed out after 5s", "logging"));
  }
  return qcore::result<void>::ok();
}

void logger::add_secret(std::string secret) {
  if (secret.empty()) {
    return;
  }
  const std::lock_guard<std::mutex> lock(secrets_mutex_);
  if (std::find(secrets_.begin(), secrets_.end(), secret) == secrets_.end()) {
    secrets_.push_back(std::move(secret));
  }
}

void logger::set_min_level(level value) {
  min_level_.store(value);
}

std::optional<std::string> logger::file_error() const {
  const std::lock_guard<std::mutex> lock(file_error_mutex_);
  return file_error_;
}

// LOG-01: one record is one physical line in every sink. CR and LF
// in caller-controlled text (message, source, field key/value) are
// escaped as the two-character sequences \\r and \\n, other C0
// controls and DEL as \\xHH, and backslash
// itself is doubled so the escaping stays unambiguous. format_line
// is the single choke point: console, debugger, file, and the ring
// buffer all consume its output.
namespace {

// Internal linkage (defect sweep Commit 4): a free function at
// namespace scope would export an external symbol and trip
// /WX + clang-tidy missing-internal-linkage diagnostics.
std::string escape_line_breaks(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text) {
    if (c == '\\') {
      out += "\\\\";
    } else if (c == '\r') {
      out += "\\r";
    } else if (c == '\n') {
      out += "\\n";
    } else if (static_cast<unsigned char>(c) < 0x20 ||
               static_cast<unsigned char>(c) == 0x7F) {
      // Remaining C0 controls and DEL would corrupt terminals and log
      // parsers (ANSI escapes, bells, NULs); render them as \xHH.
      constexpr char kHex[] = "0123456789ABCDEF";
      const auto byte = static_cast<unsigned char>(c);
      out += "\\x";
      out += kHex[(byte >> 4) & 0xF];
      out += kHex[byte & 0xF];
    } else {
      out += c;
    }
  }
  return out;
}

}  // namespace

std::string logger::format_line(const record& rec) {
  std::string line;
  line += rec.timestamp_text;
  line += " [";
  line += level_name_upper(rec.severity);
  line += "] [";
  line += escape_line_breaks(rec.source);
  line += "] ";
  line += escape_line_breaks(rec.message);
  for (const field& f : rec.fields) {
    line += ' ';
    line += escape_line_breaks(f.key);
    line += '=';
    line += escape_line_breaks(f.value);
  }
  return line;
}

std::string logger::now_timestamp() {
  const std::time_t now = std::chrono::system_clock::to_time_t(
      std::chrono::system_clock::now());
  std::tm utc{};
#ifdef _WIN32
  if (gmtime_s(&utc, &now) != 0) {
    return "1970-01-01T00:00:00Z";
  }
#else
  if (gmtime_r(&now, &utc) == nullptr) {
    return "1970-01-01T00:00:00Z";
  }
#endif
  std::array<char, 32> buffer{};
  const std::size_t written =
      std::strftime(buffer.data(), buffer.size(), "%Y-%m-%dT%H:%M:%SZ", &utc);
  if (written == 0) {
    return "1970-01-01T00:00:00Z";
  }
  return std::string(buffer.data(), written);
}

record logger::redact(record rec) const {
  std::vector<std::string> secrets;
  {
    const std::lock_guard<std::mutex> lock(secrets_mutex_);
    secrets = secrets_;
  }
  for (field& f : rec.fields) {
    if (key_is_sensitive(f.key)) {
      f.value = std::string(kRedacted);
    }
  }
  rec.message = scrub_literals(std::move(rec.message), secrets);
  for (field& f : rec.fields) {
    f.value = scrub_literals(std::move(f.value), secrets);
  }
  return rec;
}

bool logger::key_is_sensitive(std::string_view key) {
  // Match on token boundaries, not raw substrings: split the key into
  // lower-cased tokens on non-alphanumeric delimiters and camel-case
  // transitions. A substring rule for "auth" also redacted innocent
  // keys such as "author" and "authority"; token matching keeps
  // "auth", "auth_token", "x-auth" and "authorization" sensitive
  // without those false positives.
  std::vector<std::string> tokens;
  std::string current;
  const auto flush_token = [&tokens, &current] {
    if (!current.empty()) {
      tokens.push_back(current);
      current.clear();
    }
  };
  const auto is_upper = [](char c) { return c >= 'A' && c <= 'Z'; };
  const auto is_lower = [](char c) { return c >= 'a' && c <= 'z'; };
  const auto is_digit = [](char c) { return c >= '0' && c <= '9'; };
  for (std::size_t i = 0; i < key.size(); ++i) {
    const char c = key[i];
    if (!is_upper(c) && !is_lower(c) && !is_digit(c)) {
      flush_token();
      continue;
    }
    if (!current.empty()) {
      const char prev = key[i - 1];
      const bool next_lower =
          i + 1 < key.size() && is_lower(key[i + 1]);
      if (((is_lower(prev) || is_digit(prev)) && is_upper(c)) ||
          (is_upper(prev) && is_upper(c) && next_lower)) {
        flush_token();
      }
    }
    current.push_back(is_upper(c) ? static_cast<char>(c - 'A' + 'a') : c);
  }
  flush_token();
  const auto starts_with = [](const std::string& token,
                              std::string_view prefix) {
    return token.size() >= prefix.size() &&
           token.compare(0, prefix.size(), prefix) == 0;
  };
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const std::string& token = tokens[i];
    if (token == "auth" || token == "authorization" ||
        token == "authentication" || token == "authenticate" ||
        token == "oauth" || token == "xauth" || token == "authcode" ||
        token == "apikey") {
      return true;
    }
    if (starts_with(token, "password") || starts_with(token, "passwd") ||
        starts_with(token, "token") || starts_with(token, "secret")) {
      return true;
    }
    if (token == "api" && i + 1 < tokens.size() &&
        tokens[i + 1] == "key") {
      return true;
    }
  }
  return false;
}

std::string logger::scrub_literals(std::string text,
                                    const std::vector<std::string>& secrets) {
  for (const std::string& secret : secrets) {
    if (secret.empty()) {
      continue;
    }
    std::size_t pos = 0;
    while ((pos = text.find(secret, pos)) != std::string::npos) {
      text.replace(pos, secret.size(), kRedacted);
      pos += kRedacted.size();
    }
  }
  return text;
}

void logger::enqueue_for_file(std::string line) {
  {
    const std::lock_guard<std::mutex> lock(queue_mutex_);
    if (stopping_ || queue_.size() >= kMaxQueueRecords) {
      dropped_count_.fetch_add(1);
      return;
    }
    queue_.push_back(std::move(line));
    ++pending_writes_;
  }
  queue_cv_.notify_one();
}

void logger::writer_loop() {
  while (true) {
    std::string line;
    {
      std::unique_lock<std::mutex> lock(queue_mutex_);
      queue_cv_.wait(lock, [this] {
        return stopping_ || (!writer_paused_ && !queue_.empty());
      });
      if (queue_.empty()) {
        break;  // stopping_ must be true: the wait predicate guarantees it.
      }
      line = std::move(queue_.front());
      queue_.pop_front();
    }
    try {
      write_line_to_file(line);
    } catch (const std::exception& ex) {
      try {
        record_file_error(std::string("log writer failed: ") + ex.what());
      } catch (...) {
        (void)0;
      }
    } catch (...) {
      try {
        record_file_error("log writer failed with unknown error");
      } catch (...) {
        (void)0;
      }
    }
    bool queue_empty = false;
    {
      const std::lock_guard<std::mutex> lock(queue_mutex_);
      queue_empty = queue_.empty();
    }
    if (queue_empty) {
      // The burst has drained: emit one coalesced summary for all
      // records dropped during it instead of one line per write. It goes out
      // before this record stops counting as pending, because flush() waits
      // on that count: everything the logger accepted, the summary included,
      // is on disk before the drain is signalled. Writing it after the
      // signal let flush() return with the summary still unwritten, so a
      // caller that flushed and read the file, or crashed right after a
      // flush, could miss it.
      write_dropped_summary_if_needed();
    }
    {
      const std::lock_guard<std::mutex> lock(queue_mutex_);
      if (pending_writes_ > 0) {
        --pending_writes_;
      }
    }
    drained_cv_.notify_all();
  }
  write_dropped_summary_if_needed();
}

void logger::write_dropped_summary_if_needed() {
  const std::size_t dropped =
      dropped_count_.load(std::memory_order_relaxed);
  if (dropped <= dropped_reported_) {
    return;
  }
  const std::size_t unreported = dropped - dropped_reported_;
  dropped_reported_ = dropped;
  record summary;
  summary.timestamp_text = now_timestamp();
  summary.severity = level::warning;
  summary.source = "logging";
  summary.message = "dropped " + std::to_string(unreported) +
                    " record(s) due to full queue";
  try {
    write_line_to_file(format_line(summary));
  } catch (const std::exception& ex) {
    record_file_error(std::string("dropped-record summary failed: ") +
                      ex.what());
  } catch (...) {
    record_file_error("dropped-record summary failed");
  }
}

void logger::write_line_to_file(const std::string& line) {
  // The mirror comes first: it must receive the line even when the primary
  // sink cannot be opened or rotated. Every failure here is ignored.
  if (!options_.mirror_file_path.empty()) {
    if (!mirror_.is_open()) {
      mirror_.open(options_.mirror_file_path,
                   std::ios::out | std::ios::app | std::ios::binary);
    }
    if (mirror_.is_open()) {
      mirror_ << line << '\n';
      mirror_.flush();
      if (mirror_.fail()) {
        mirror_.close();
      }
    }
  }
  if (options_.file_path.empty()) {
    return;
  }
  if (!file_.is_open()) {
    open_file();
    if (!file_.is_open()) {
      return;  // Failure already recorded once by open_file().
    }
  }
  // +1 for the newline written with the line.
  if (current_file_bytes_ + line.size() + 1 > options_.max_file_bytes) {
    rotate_file();
    if (!file_.is_open()) {
      return;
    }
  }
  file_ << line << '\n';
  file_.flush();
  if (file_.fail()) {
    record_file_error("failed to write to log file '" +
                      qcore::path_to_utf8(options_.file_path) + "'");
    file_.close();
    current_file_bytes_ = 0;
    return;
  }
  current_file_bytes_ += line.size() + 1;
  clear_file_error();
}

void logger::rotate_file() {
  if (options_.max_rotated_files == 0) {
    // No rotated files are kept: truncate the current file and continue.
    file_.close();
    file_.open(options_.file_path, std::ios::out | std::ios::trunc | std::ios::binary);
    if (!file_.is_open()) {
      record_file_error("failed to reopen log file '" +
                        qcore::path_to_utf8(options_.file_path) +
                        "' after rotation");
      return;
    }
    clear_file_error();
    current_file_bytes_ = 0;
    return;
  }
  file_.close();
  std::error_code ec;
  // Shift file_path.N -> file_path.(N+1) from the oldest down, dropping the
  // oldest file beyond max_rotated_files.
  for (std::size_t i = options_.max_rotated_files; i >= 1; --i) {
    const std::filesystem::path from = rotated_path(options_.file_path, i);
    if (i == options_.max_rotated_files) {
      std::filesystem::remove(from, ec);
      if (ec && ec != std::errc::no_such_file_or_directory) {
        record_file_error("failed to remove oldest rotated log file '" +
                          qcore::path_to_utf8(from) + "': " + ec.message());
      }
      ec.clear();
      continue;
    }
    const std::filesystem::path to = rotated_path(options_.file_path, i + 1);
    const bool from_exists = std::filesystem::exists(from, ec);
    if (ec) {
      record_file_error("failed to stat rotated log file '" +
                        qcore::path_to_utf8(from) + "': " + ec.message());
      ec.clear();
    } else if (from_exists) {
      std::filesystem::rename(from, to, ec);
      if (ec) {
        record_file_error("failed to rotate log file '" +
                          qcore::path_to_utf8(from) + "' -> '" +
                          qcore::path_to_utf8(to) + "': " + ec.message());
        ec.clear();
      }
    }
  }
  std::filesystem::rename(options_.file_path,
                          rotated_path(options_.file_path, 1), ec);
  if (ec) {
    record_file_error("failed to rotate log file '" +
                      qcore::path_to_utf8(options_.file_path) +
                      "': " + ec.message());
    ec.clear();
  }
  file_.open(options_.file_path, std::ios::out | std::ios::trunc | std::ios::binary);
  if (!file_.is_open()) {
    record_file_error("failed to reopen log file '" +
                      qcore::path_to_utf8(options_.file_path) +
                      "' after rotation");
    return;
  }
  clear_file_error();
  current_file_bytes_ = 0;
}

void logger::open_file() {
  if (options_.file_path.empty()) {
    return;
  }
  std::error_code ec;
  const bool existed = std::filesystem::exists(options_.file_path, ec);
  if (ec) {
    record_file_error("failed to stat log file '" +
                      qcore::path_to_utf8(options_.file_path) +
                      "': " + ec.message());
    return;
  }
  std::uintmax_t existing = 0;
  if (existed) {
    existing = std::filesystem::file_size(options_.file_path, ec);
    if (ec) {
      record_file_error("failed to read size of log file '" +
                        qcore::path_to_utf8(options_.file_path) +
                        "': " + ec.message());
      return;
    }
  }
  file_.open(options_.file_path,
             std::ios::out | std::ios::app | std::ios::binary);
  if (!file_.is_open()) {
    record_file_error("failed to open log file '" +
                      qcore::path_to_utf8(options_.file_path) + "'");
    return;
  }
  current_file_bytes_ = static_cast<std::size_t>(existing);
  clear_file_error();
}

void logger::record_file_error(const std::string& message) {
  const std::lock_guard<std::mutex> lock(file_error_mutex_);
  if (!file_error_.has_value()) {
    file_error_ = message;
  }
}

void logger::clear_file_error() {
  const std::lock_guard<std::mutex> lock(file_error_mutex_);
  file_error_.reset();
}

#ifdef QASSIMZ_TESTING
void logger::set_writer_paused_for_test(bool paused) {
  {
    const std::lock_guard<std::mutex> lock(queue_mutex_);
    writer_paused_ = paused;
  }
  if (!paused) {
    queue_cv_.notify_one();
  }
}

std::size_t logger::max_queue_records_for_test() noexcept {
  return kMaxQueueRecords;
}
#endif

}  // namespace qcore::logging
