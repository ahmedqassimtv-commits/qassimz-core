// qcore::logging — structured, async, redacting logger (Phase 2).
//
// Design notes:
//  * Redaction is fail-closed: every record is redacted in log() BEFORE it
//    is stored in the ring buffer or handed to any sink, so a breadcrumb
//    can never leak a secret.
//  * The file sink is asynchronous: log() never blocks on disk I/O. A
//    bounded queue (1024 records) feeds a single writer thread; when the
//    queue is full the record is dropped and dropped_count() increments.
//  * flush() returns qcore::result<void>: the error/result model landed
//    in qcore-base in Phase 2 (qcore/result.hpp + qcore/error.hpp), so
//    flush() reports the 5s drain timeout as
//    qcore::errors::kInternal ("log flush timed out after 5s", "logging").
//    A success result means the queue drained (or no file sink is
//    configured).
#pragma once

#include "qcore/error.hpp"
#include "qcore/result.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

namespace qcore::logging {

enum class level : std::uint8_t { trace = 0, debug, info, warning, error, fatal };

// "trace" / "debug" / "info" / "warning" / "error" / "fatal".
std::string_view level_name(level value);

struct field {
  std::string key;
  std::string value;
};

struct record {
  level severity = level::info;
  std::string message;         // already redacted
  std::string timestamp_text;  // ISO 8601 UTC, e.g. "2026-11-29T13:00:00Z"
  std::string source;          // caller component tag
  std::vector<field> fields;   // already redacted
};

// Fixed-size breadcrumb snapshot (v0.2.1): the no-allocation form of
// `record` for the crash handler. Every field is a bounded char array,
// always NUL-terminated; over-long values are truncated, never
// overflowed. `level` holds the level_name() text ("info", ...).
struct breadcrumb_snapshot {
  char timestamp[32] = {};
  char level[8] = {};
  char source[64] = {};
  char message[256] = {};
};

struct logger_options {
  level min_level = level::info;
  std::filesystem::path file_path;  // empty = no file sink
  // Optional second file, written best-effort alongside file_path: the same
  // lines, never rotated, and a failure to open or write it is ignored (no
  // file_error, no drop count, no effect on log()). For an app that wants its
  // trace somewhere the user already has open, such as next to its
  // executable, as well as in its data folder.
  std::filesystem::path mirror_file_path;
  std::size_t max_file_bytes = std::size_t{1024} * 1024;
  std::size_t max_rotated_files = 3;  // keeps file_path, file_path.1 .. file_path.<max>
  std::size_t ring_capacity = 256;
  bool console_sink = true;
  bool debugger_sink = true;  // Windows OutputDebugStringA; no-op elsewhere
};

// Thread-safe structured logger. log() is callable concurrently from many
// threads; it never blocks on disk I/O and never throws for a sink failure
// (a failed file sink is reported once via file_error()).
class logger {
 public:
  explicit logger(logger_options options = {});
  ~logger();

  logger(const logger&) = delete;
  logger& operator=(const logger&) = delete;
  logger(logger&&) = delete;
  logger& operator=(logger&&) = delete;

  void log(level severity, std::string message, std::string source = {},
           std::vector<field> fields = {});

  void trace(std::string message, std::string source = {},
             std::vector<field> fields = {});
  void debug(std::string message, std::string source = {},
             std::vector<field> fields = {});
  void info(std::string message, std::string source = {},
            std::vector<field> fields = {});
  void warning(std::string message, std::string source = {},
               std::vector<field> fields = {});
  void error(std::string message, std::string source = {},
             std::vector<field> fields = {});
  void fatal(std::string message, std::string source = {},
             std::vector<field> fields = {});

  // Process-wide logger used by the crash handler to collect breadcrumbs.
  static logger& instance();
  // Stores the options the global instance is built with. MUST be called
  // before instance() is first used (single-threaded setup); calls made
  // after the instance exists are ignored.
  static void set_instance_options(logger_options options);

  // Oldest -> newest, at most max_count entries.
  std::vector<record> recent_breadcrumbs(std::size_t max_count) const;

  // No-allocation breadcrumb snapshot for the crash handler (v0.2.1):
  // copies the most recent breadcrumbs (oldest -> newest) into the
  // caller's fixed-size snapshots with bounded, truncating copies.
  // Never allocates, never blocks: the ring lock is taken with
  // try_to_lock, and on contention (another thread is mid-log, or the
  // crash happened inside log() itself) returns 0 so the caller can
  // mark breadcrumbs unavailable instead of deadlocking in a dying
  // process. Returns the number of snapshots written.
  std::size_t copy_recent_breadcrumbs(
      std::span<breadcrumb_snapshot> out,
      bool* out_available = nullptr) const noexcept;

  // Crash-safe wrapper around the global instance (F-18 / A-10): if
  // instance() has not been constructed yet (or has already been destroyed),
  // sets *out_available = false (when non-null) and returns 0 without
  // constructing the global logger or allocating.
  static std::size_t copy_recent_breadcrumbs_if_constructed(
      std::span<breadcrumb_snapshot> out,
      bool* out_available = nullptr) noexcept;

  // Records dropped because the async file queue was full.
  std::size_t dropped_count() const;

  // Blocks until the async file queue drains. Returns a success result
  // on success, or an error with code qcore::errors::kInternal if the
  // queue did not drain within 5 seconds. Always succeeds when no file
  // sink is configured.
  qcore::result<void> flush();

  // Registers a literal value to scrub from every message and field value
  // (all occurrences replaced with "[REDACTED]"). Empty values are ignored.
  void add_secret(std::string secret);

  void set_min_level(level value);

  // The first file-sink failure, if any (e.g. the log file could not be
  // opened). Empty when the file sink is healthy or not configured.
  // log() still succeeds for the console sink and the ring buffer when the
  // file sink has failed.
  std::optional<std::string> file_error() const;

#ifdef QASSIMZ_TESTING
  // Blocks the async writer thread from popping queued records so tests
  // can fill the queue deterministically from a single thread (L-02).
  void set_writer_paused_for_test(bool paused);
  static std::size_t max_queue_records_for_test() noexcept;
#endif

 private:
  static constexpr std::size_t kMaxQueueRecords = 1024;
  static constexpr std::size_t kFlushTimeoutSeconds = 5;

  // One line per record: "<timestamp> [<LEVEL>] [<source>] message k=v ...".
  static std::string format_line(const record& rec);
  // ISO 8601 UTC ("%Y-%m-%dT%H:%M:%SZ") for the current instant.
  static std::string now_timestamp();
  // Applies key-based redaction and literal-secret scrubbing to a record.
  // The returned record is safe to store and to hand to any sink.
  record redact(record rec) const;
  static bool key_is_sensitive(std::string_view key);
  static std::string scrub_literals(std::string text,
                                     const std::vector<std::string>& secrets);

  void enqueue_for_file(std::string line);
  void writer_loop();
  // Writes one already-formatted line to the file, rotating first when the
  // file would exceed max_file_bytes. Runs on the writer thread only.
  void write_line_to_file(const std::string& line);
  // Emits one summary line for records dropped since the last summary.
  // Runs on the writer thread only.
  void write_dropped_summary_if_needed();
  void rotate_file();
  void open_file();
  void record_file_error(const std::string& message);
  void clear_file_error();

  logger_options options_;
  std::atomic<level> min_level_;

  // Ring buffer of redacted records (oldest at front).
  mutable std::mutex ring_mutex_;
  std::deque<record> ring_;

  // Registered literal secrets.
  mutable std::mutex secrets_mutex_;
  std::vector<std::string> secrets_;

  // Console sink serialisation (one mutex so lines never interleave).
  mutable std::mutex console_mutex_;

  // Async file sink: bounded queue + writer thread.
  mutable std::mutex queue_mutex_;
  std::condition_variable queue_cv_;
  std::condition_variable drained_cv_;
  std::deque<std::string> queue_;
  std::size_t pending_writes_ = 0;  // queued but not yet written to disk
  bool stopping_ = false;
  bool writer_paused_ = false;
  std::atomic<std::size_t> dropped_count_{0};
  std::size_t dropped_reported_ = 0;  // writer thread only
  std::thread writer_thread_;

  // File sink state — touched only by the writer thread, except
  // file_error_, which is read from any thread via file_error().
  std::ofstream file_;
  // Best-effort mirror sink (mirror_file_path). Opened by the writer thread;
  // failures are ignored on purpose.
  std::ofstream mirror_;
  std::size_t current_file_bytes_ = 0;
  mutable std::mutex file_error_mutex_;
  std::optional<std::string> file_error_;
};

}  // namespace qcore::logging
