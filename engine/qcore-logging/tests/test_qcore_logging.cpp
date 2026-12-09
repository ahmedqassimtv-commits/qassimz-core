// Real GoogleTest suite for qcore-logging.
// No placeholders, no skipped tests: every test asserts real behaviour.
#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "gtest/gtest.h"
#include "qcore/logging.hpp"
#include "qcore/memory_monitor.hpp"

namespace {

namespace fs = std::filesystem;
using qcore::logging::breadcrumb_snapshot;
using qcore::logging::field;
using qcore::logging::level;
using qcore::logging::level_name;
using qcore::logging::logger;
using qcore::logging::logger_options;

// Fresh temp directory per test, removed at test end.
class TempDir {
 public:
  TempDir() {
    static std::atomic<unsigned> counter{0};
    const unsigned n = counter.fetch_add(1);
    // Unique per process: a bare counter restarts at 0 in every
    // test binary, so parallel ctest runs collided on the same
    // directory (one process's remove_all deleted another's log
    // mid-test — the LogInjectionNewlineEscaped flake).
    static const unsigned process_tag = [] {
      std::random_device rd;
      return static_cast<unsigned>(rd());
    }();
    std::error_code ec;
    path_ = fs::temp_directory_path(ec) /
            ("qcore_logging_test_" + std::to_string(process_tag) +
             "_" + std::to_string(n));
    EXPECT_FALSE(ec) << "could not resolve the temp directory";
    fs::create_directories(path_, ec);
    EXPECT_FALSE(ec) << "could not create temp dir " << path_.string();
  }

  ~TempDir() {
    std::error_code ec;
    try {
      fs::remove_all(path_, ec);
    } catch (...) {
      ec.clear();
    }
  }

  TempDir(const TempDir&) = delete;
  TempDir& operator=(const TempDir&) = delete;
  TempDir(TempDir&&) = delete;
  TempDir& operator=(TempDir&&) = delete;

  const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

// Pins the process working directory to a directory the test owns and
// restores the previous one on scope exit. ctest spawns the binary with the
// build tree as its working directory; a bare run uses whatever directory
// the caller was in. Pinning it here means the test's outcome cannot depend
// on either, and a relative path added to it later would land inside the
// test's own temp directory instead of the caller's.
class ScopedWorkingDirectory {
 public:
  explicit ScopedWorkingDirectory(const fs::path& dir) {
    std::error_code ec;
    previous_ = fs::current_path(ec);
    if (ec) {
      previous_.clear();
      return;
    }
    fs::current_path(dir, ec);
  }

  ~ScopedWorkingDirectory() {
    if (previous_.empty()) {
      return;
    }
    std::error_code ec;
    fs::current_path(previous_, ec);
  }

  ScopedWorkingDirectory(const ScopedWorkingDirectory&) = delete;
  ScopedWorkingDirectory& operator=(const ScopedWorkingDirectory&) = delete;
  ScopedWorkingDirectory(ScopedWorkingDirectory&&) = delete;
  ScopedWorkingDirectory& operator=(ScopedWorkingDirectory&&) = delete;

 private:
  fs::path previous_;
};

std::string read_file(const fs::path& path) {
  std::ifstream in(path, std::ios::in | std::ios::binary);
  if (!in) {
    return {};
  }
  std::ostringstream contents;
  contents << in.rdbuf();
  return contents.str();
}

bool file_contains(const fs::path& path, const std::string& needle) {
  return read_file(path).find(needle) != std::string::npos;
}

// Quiet logger: no console output, no debugger sink, no file unless a test
// sets file_path.
logger_options base_options() {
  logger_options options;
  options.console_sink = false;
  options.debugger_sink = false;
  return options;
}

TEST(Logging, LevelNameIsLowercase) {
  EXPECT_EQ(level_name(level::trace), std::string_view{"trace"});
  EXPECT_EQ(level_name(level::debug), std::string_view{"debug"});
  EXPECT_EQ(level_name(level::info), std::string_view{"info"});
  EXPECT_EQ(level_name(level::warning), std::string_view{"warning"});
  EXPECT_EQ(level_name(level::error), std::string_view{"error"});
  EXPECT_EQ(level_name(level::fatal), std::string_view{"fatal"});
}

TEST(Logging, LevelFilteringDropsBelowMinLevel) {
  logger_options options = base_options();
  options.min_level = level::info;
  options.ring_capacity = 16;
  logger log(options);
  log.debug("debug message", "test");
  log.trace("trace message", "test");
  log.info("info message", "test");
  log.error("error message", "test");
  const auto crumbs = log.recent_breadcrumbs(10);
  ASSERT_EQ(crumbs.size(), 2u);
  EXPECT_EQ(crumbs[0].message, "info message");
  EXPECT_EQ(crumbs[1].message, "error message");
  // Timestamps are ISO 8601 UTC: "2026-11-29T13:00:00Z" (20 chars, ends Z).
  EXPECT_EQ(crumbs[0].timestamp_text.size(), 20u);
  EXPECT_EQ(crumbs[0].timestamp_text.back(), 'Z');
  EXPECT_EQ(crumbs[0].timestamp_text[4], '-');
  EXPECT_EQ(crumbs[0].timestamp_text[10], 'T');
}

TEST(Logging, SetMinLevelFiltersAtRuntime) {
  logger_options options = base_options();
  logger log(options);  // Default min level is info.
  log.debug("before", "test");
  log.set_min_level(level::debug);
  log.debug("after", "test");
  const auto crumbs = log.recent_breadcrumbs(10);
  ASSERT_EQ(crumbs.size(), 1u);
  EXPECT_EQ(crumbs[0].message, "after");
}

TEST(Logging, ConvenienceWrappersLogAtTheirLevels) {
  logger_options options = base_options();
  options.min_level = level::trace;
  logger log(options);
  log.trace("t", "test");
  log.debug("d", "test");
  log.info("i", "test");
  log.warning("w", "test");
  log.error("e", "test");
  log.fatal("f", "test");
  const auto crumbs = log.recent_breadcrumbs(10);
  ASSERT_EQ(crumbs.size(), 6u);
  EXPECT_EQ(crumbs[0].severity, level::trace);
  EXPECT_EQ(crumbs[1].severity, level::debug);
  EXPECT_EQ(crumbs[2].severity, level::info);
  EXPECT_EQ(crumbs[3].severity, level::warning);
  EXPECT_EQ(crumbs[4].severity, level::error);
  EXPECT_EQ(crumbs[5].severity, level::fatal);
}

TEST(Logging, FileWritingAndFlushMakesContentPresent) {
  TempDir dir;
  logger_options options = base_options();
  options.file_path = dir.path() / "app.log";
  logger log(options);
  log.info("hello file sink", "test", {{"k", "v"}});
  EXPECT_TRUE(log.flush().has_value());
  EXPECT_EQ(log.dropped_count(), 0u);
  EXPECT_TRUE(file_contains(options.file_path, "hello file sink"));
  EXPECT_TRUE(file_contains(options.file_path, "[INFO]"));
  EXPECT_TRUE(file_contains(options.file_path, "[test]"));
  EXPECT_TRUE(file_contains(options.file_path, "k=v"));
  EXPECT_FALSE(log.file_error().has_value());
}

// The mirror sink (logger_options::mirror_file_path) gets the same lines as
// the primary file sink, so an app can keep its trace next to the executable
// as well as in its data folder.
TEST(Logging, MirrorFileSinkGetsTheSameLines) {
  TempDir dir;
  logger_options options = base_options();
  options.file_path = dir.path() / "app.log";
  options.mirror_file_path = dir.path() / "mirror.log";
  logger log(options);
  log.info("mirrored line", "test", {{"k", "v"}});
  EXPECT_TRUE(log.flush().has_value());
  EXPECT_TRUE(file_contains(options.file_path, "mirrored line"));
  EXPECT_TRUE(file_contains(options.mirror_file_path, "mirrored line"));
  EXPECT_FALSE(log.file_error().has_value());
}

// The mirror is best effort: a path that cannot be opened is ignored, the
// primary sink keeps working, and file_error() stays empty.
TEST(Logging, UnwritableMirrorIsIgnored) {
  TempDir dir;
  logger_options options = base_options();
  options.file_path = dir.path() / "app.log";
  // A directory can never be opened as a file.
  options.mirror_file_path = dir.path();
  logger log(options);
  log.info("primary still works", "test");
  EXPECT_TRUE(log.flush().has_value());
  EXPECT_TRUE(file_contains(options.file_path, "primary still works"));
  EXPECT_FALSE(log.file_error().has_value());
  EXPECT_EQ(log.dropped_count(), 0u);
}

// LOG-01 (defect sweep Commit 3): CR/LF in a message, source, or
// field must be escaped before writing, so one record is always one
// physical line — a forged "\r\nFAKE" line can never appear.
// L-02: the queue-full path is forced, never raced, and the file is only
// read once the writer thread has provably finished. Two things made this
// test flaky before: flush() drains the queue but does not cover the
// coalesced summary line, which the writer thread emits after the drain
// (so reading the file straight after flush() raced the writer: 2 of 100
// ctest runs failed on it), and the test had no opinion about the working
// directory it ran in. Now the writer is paused so the bounded queue fills
// from one thread with an exact overflow count, the logger is destroyed
// before the file is read (the destructor joins the writer, and the writer
// emits the summary on the way out), and the working directory is pinned to
// a directory the test owns.
TEST(Logging, DroppedRecordsProduceSummaryLine) {
  TempDir dir;
  const fs::path pinned_dir = dir.path() / "cwd";
  std::error_code ec;
  ASSERT_TRUE(fs::create_directories(pinned_dir, ec));
  ASSERT_FALSE(ec) << "could not create " << pinned_dir.string();
  ScopedWorkingDirectory working_directory(pinned_dir);
  std::error_code cwd_ec;
  const fs::path pinned_check = fs::current_path(cwd_ec);
  ASSERT_FALSE(cwd_ec) << "could not read the working directory";
  EXPECT_TRUE(fs::equivalent(pinned_check, pinned_dir, cwd_ec));
  EXPECT_FALSE(cwd_ec) << "the working directory is not the pinned one";

  logger_options options = base_options();
  // Absolute, inside the test's own temp directory: no part of this test
  // can write where it was launched from.
  options.file_path = dir.path() / "dropped.log";
  const std::size_t capacity = logger::max_queue_records_for_test();
  constexpr std::size_t kExpectedDrops = 7;
  {
    logger log(options);
    // Block the writer thread before enqueueing so the bounded queue fills
    // deterministically from a single thread with an exact overflow count.
    log.set_writer_paused_for_test(true);
    for (std::size_t i = 0; i < capacity + kExpectedDrops; ++i) {
      log.info("deterministic record filling the bounded file queue", "test");
    }
    EXPECT_EQ(log.dropped_count(), kExpectedDrops);
    log.set_writer_paused_for_test(false);
    ASSERT_TRUE(log.flush().has_value());
  }  // ~logger() joins the writer thread: the summary is on disk here.

  std::string all;
  for (const auto& entry : fs::directory_iterator(dir.path())) {
    if (!entry.is_regular_file(ec) || ec) {
      ec.clear();
      continue;
    }
    all += read_file(entry.path());
  }
  EXPECT_NE(all.find("[WARNING]"), std::string::npos);
  EXPECT_NE(all.find("[logging]"), std::string::npos);
  constexpr std::string_view kSummary = "dropped 7 record(s) due to full queue";
  EXPECT_NE(all.find(kSummary), std::string::npos);
  // One coalesced summary for the whole burst, not one line per drop.
  std::size_t summaries = 0;
  for (std::size_t pos = all.find("due to full queue");
       pos != std::string::npos;
       pos = all.find("due to full queue", pos + 1)) {
    ++summaries;
  }
  EXPECT_EQ(summaries, 1u);
}

// flush() must cover the coalesced dropped-record summary. The writer used
// to emit that summary after the drain signal that releases flush(), so a
// caller that flushed and immediately read the file (or crashed right after
// the flush) could miss it. The overflow is forced with the same
// QASSIMZ_TESTING writer pause as the test above; the file is then read
// straight after flush() with the logger still alive, because the join in
// ~logger() is exactly the step this test refuses to rely on.
TEST(Logging, FlushCoversDroppedSummary) {
  TempDir dir;
  logger_options options = base_options();
  options.file_path = dir.path() / "flush-summary.log";
  const std::size_t capacity = logger::max_queue_records_for_test();
  constexpr std::size_t kExpectedDrops = 7;
  logger log(options);
  // Block the writer so the bounded queue fills deterministically from one
  // thread with an exact overflow count.
  log.set_writer_paused_for_test(true);
  for (std::size_t i = 0; i < capacity + kExpectedDrops; ++i) {
    log.info("record filling the bounded file queue before a flush", "test");
  }
  EXPECT_EQ(log.dropped_count(), kExpectedDrops);
  log.set_writer_paused_for_test(false);
  ASSERT_TRUE(log.flush().has_value());
  // No destruction and no join: everything the logger accepted, including
  // the one summary line for the burst, has to be on disk when flush()
  // returns.
  const std::string all = read_file(options.file_path);
  EXPECT_NE(all.find("dropped 7 record(s) due to full queue"),
            std::string::npos);
}

TEST(Logging, FatalRecordIsOnDiskWhenLogReturns) {
  TempDir dir;
  logger_options options = base_options();
  options.file_path = dir.path() / "fatal.log";
  logger log(options);
  log.fatal("fatal-record-visible", "test");
  // Neither flush() nor destruction has run: a fatal record must already
  // be written to the file when log() returns.
  EXPECT_TRUE(file_contains(options.file_path, "fatal-record-visible"));
  EXPECT_TRUE(file_contains(options.file_path, "[FATAL]"));
}

TEST(Logging, ControlBytesAreEscapedAsHex) {
  TempDir dir;
  logger_options options = base_options();
  options.file_path = dir.path() / "ctl.log";
  logger log(options);
  std::string message = "ctl";
  message.push_back('\x01');
  message.push_back('\x07');
  message.push_back('\x1B');
  message.push_back('\x7F');
  message.push_back('\t');
  message += "end";
  log.info(message, "test");
  ASSERT_TRUE(log.flush().has_value());
  const std::string content = read_file(options.file_path);
  EXPECT_NE(content.find("ctl\\x01\\x07\\x1B\\x7F\\x09end"),
            std::string::npos);
  EXPECT_EQ(content.find('\x01'), std::string::npos);
  EXPECT_EQ(content.find('\x1B'), std::string::npos);
  EXPECT_EQ(content.find('\x7F'), std::string::npos);
  EXPECT_EQ(content.find('\t'), std::string::npos);
}

TEST(Logging, LogInjectionNewlineEscaped) {
  TempDir dir;
  logger_options options = base_options();
  options.file_path = dir.path() / "app.log";
  logger log(options);
  log.info("real\r\nFAKE forged line", "test",
           {{"k", "v\nFAKE2"}, {"bad\rkey", "x"}});
  EXPECT_TRUE(log.flush().has_value());
  const std::string content = read_file(options.file_path);
  // Exactly one physical line (the trailing newline of the record).
  EXPECT_EQ(std::count(content.begin(), content.end(), '\n'), 1);
  ASSERT_FALSE(content.empty());
  const std::size_t line_ending =
      content.ends_with("\r\n") ? 2U : 1U;
  ASSERT_GE(content.size(), line_ending);
  EXPECT_EQ(content.find_first_of("\r\n"), content.size() - line_ending);
  EXPECT_NE(content.find("real\\r\\nFAKE forged line"),
            std::string::npos);
  EXPECT_NE(content.find("k=v\\nFAKE2"), std::string::npos);
  EXPECT_NE(content.find("bad\\rkey=x"), std::string::npos);
}

TEST(Logging, FlushWithoutFileSinkReturnsOk) {
  logger log(base_options());
  log.info("no file sink", "test");
  EXPECT_TRUE(log.flush().has_value());
}

TEST(Logging, RotationProducesRotatedFile) {
  TempDir dir;
  logger_options options = base_options();
  options.file_path = dir.path() / "app.log";
  options.max_file_bytes = 256;
  options.max_rotated_files = 3;
  logger log(options);
  // Each formatted line is ~117 bytes, so two lines fit in 256 bytes and
  // every third line triggers a rotation. After 10 lines the distribution
  // is: current = lines 8,9; .1 = 6,7; .2 = 4,5; .3 = 2,3; lines 0,1 dropped.
  for (int i = 0; i < 10; ++i) {
    log.info("rotation message number " + std::to_string(i) +
                 " with padding to make the line long enough to rotate",
             "test");
  }
  EXPECT_TRUE(log.flush().has_value());
  EXPECT_TRUE(fs::exists(dir.path() / "app.log.1"));
  EXPECT_TRUE(fs::exists(dir.path() / "app.log.2"));
  EXPECT_TRUE(fs::exists(dir.path() / "app.log.3"));
  EXPECT_FALSE(fs::exists(dir.path() / "app.log.4"));
  // The newest message is in the current file.
  EXPECT_TRUE(file_contains(options.file_path, "rotation message number 9"));
  // An older retained message has rotated out of the current file...
  EXPECT_FALSE(file_contains(options.file_path, "rotation message number 2"));
  // ...but is still present in one of the rotated files.
  bool found = false;
  for (int i = 1; i <= 3; ++i) {
    if (file_contains(dir.path() / ("app.log." + std::to_string(i)),
                      "rotation message number 2")) {
      found = true;
    }
  }
  EXPECT_TRUE(found);
}

TEST(Logging, AuthRedactionUsesTokenBoundaries) {
  TempDir dir;
  logger_options options = base_options();
  options.file_path = dir.path() / "auth.log";
  logger log(options);
  log.info("boundary", "test",
           {{"auth", "secret-auth-1"},
            {"auth_token", "secret-authtoken-2"},
            {"x-auth", "secret-xauth-3"},
            {"authorization", "secret-authorization-4"},
            {"oauth", "secret-oauth-7"},
            {"xauth", "secret-xauth-8"},
            {"authcode", "secret-authcode-9"},
            {"author", "visible-author-5"},
            {"authority", "visible-authority-6"}});
  ASSERT_TRUE(log.flush().has_value());
  const std::string content = read_file(options.file_path);
  EXPECT_EQ(content.find("secret-auth-1"), std::string::npos);
  EXPECT_EQ(content.find("secret-authtoken-2"), std::string::npos);
  EXPECT_EQ(content.find("secret-xauth-3"), std::string::npos);
  EXPECT_EQ(content.find("secret-authorization-4"), std::string::npos);
  EXPECT_EQ(content.find("secret-oauth-7"), std::string::npos);
  EXPECT_EQ(content.find("secret-xauth-8"), std::string::npos);
  EXPECT_EQ(content.find("secret-authcode-9"), std::string::npos);
  EXPECT_NE(content.find("visible-author-5"), std::string::npos);
  EXPECT_NE(content.find("visible-authority-6"), std::string::npos);
}

TEST(Logging, RedactionBySensitiveKey) {
  TempDir dir;
  logger_options options = base_options();
  options.file_path = dir.path() / "app.log";
  logger log(options);
  log.info("login attempt", "auth",
           {{"username", "ahmed"},
            {"password", "hunter2"},
            {"api_key", "key-abc-123"},
            {"Authorization", "Bearer xyz"}});
  EXPECT_TRUE(log.flush().has_value());
  const std::string content = read_file(options.file_path);
  EXPECT_EQ(content.find("hunter2"), std::string::npos);
  EXPECT_EQ(content.find("key-abc-123"), std::string::npos);
  EXPECT_EQ(content.find("Bearer xyz"), std::string::npos);
  EXPECT_NE(content.find("[REDACTED]"), std::string::npos);
  EXPECT_NE(content.find("ahmed"), std::string::npos);
  // The ring buffer stores the redacted record too.
  const auto crumbs = log.recent_breadcrumbs(10);
  ASSERT_EQ(crumbs.size(), 1u);
  ASSERT_EQ(crumbs[0].fields.size(), 4u);
  EXPECT_EQ(crumbs[0].fields[0].value, "ahmed");
  EXPECT_EQ(crumbs[0].fields[1].value, "[REDACTED]");
  EXPECT_EQ(crumbs[0].fields[2].value, "[REDACTED]");
  // "Authorization" matches case-insensitively on "auth".
  EXPECT_EQ(crumbs[0].fields[3].value, "[REDACTED]");
}

TEST(Logging, LiteralSecretScrubbedFromFileAndBreadcrumbs) {
  TempDir dir;
  logger_options options = base_options();
  options.file_path = dir.path() / "app.log";
  logger log(options);
  log.add_secret("s3cr3t-literal-42");
  log.info("the token is s3cr3t-literal-42, do not share", "test",
           {{"note", "contains s3cr3t-literal-42 twice s3cr3t-literal-42"}});
  EXPECT_TRUE(log.flush().has_value());
  EXPECT_EQ(read_file(options.file_path).find("s3cr3t-literal-42"),
            std::string::npos);
  const auto crumbs = log.recent_breadcrumbs(10);
  ASSERT_EQ(crumbs.size(), 1u);
  EXPECT_EQ(crumbs[0].message.find("s3cr3t-literal-42"), std::string::npos);
  EXPECT_NE(crumbs[0].message.find("[REDACTED]"), std::string::npos);
  EXPECT_EQ(crumbs[0].fields[0].value.find("s3cr3t-literal-42"),
            std::string::npos);
  EXPECT_NE(crumbs[0].fields[0].value.find("[REDACTED]"), std::string::npos);
}

// Fail-closed rule, asserted explicitly: after logging a record containing
// a secret, the secret string must be absent from BOTH the log file AND the
// breadcrumb record.
TEST(Logging, FailClosedSecretNeverReachesFileOrRing) {
  TempDir dir;
  logger_options options = base_options();
  options.file_path = dir.path() / "app.log";
  logger log(options);
  const std::string secret = "TOPSECRET-FAILCLOSED-99";
  log.add_secret(secret);
  log.error("crash context includes " + secret, "crash",
            {{"password", secret}, {"detail", "plain value"}});
  EXPECT_TRUE(log.flush().has_value());
  const std::string file_content = read_file(options.file_path);
  EXPECT_EQ(file_content.find(secret), std::string::npos)
      << "secret leaked into the log file";
  const auto crumbs = log.recent_breadcrumbs(10);
  ASSERT_EQ(crumbs.size(), 1u);
  EXPECT_EQ(crumbs[0].message.find(secret), std::string::npos)
      << "secret leaked into the breadcrumb record";
  for (const field& f : crumbs[0].fields) {
    EXPECT_EQ(f.value.find(secret), std::string::npos)
        << "secret leaked into breadcrumb field '" << f.key << "'";
  }
}

TEST(Logging, BreadcrumbsKeepOldestToNewestWithinCapacity) {
  logger_options options = base_options();
  options.ring_capacity = 3;
  logger log(options);
  for (int i = 0; i < 5; ++i) {
    log.info("msg" + std::to_string(i), "test");
  }
  const auto crumbs = log.recent_breadcrumbs(10);
  ASSERT_EQ(crumbs.size(), 3u);
  EXPECT_EQ(crumbs[0].message, "msg2");
  EXPECT_EQ(crumbs[1].message, "msg3");
  EXPECT_EQ(crumbs[2].message, "msg4");
  // max_count caps the result, still oldest -> newest.
  const auto two = log.recent_breadcrumbs(2);
  ASSERT_EQ(two.size(), 2u);
  EXPECT_EQ(two[0].message, "msg3");
  EXPECT_EQ(two[1].message, "msg4");
  EXPECT_TRUE(log.recent_breadcrumbs(0).empty());
}

TEST(Logging, ConsoleSinkLogsWithoutCrashing) {
  logger_options options = base_options();
  options.console_sink = true;
  logger log(options);
  log.info("console sink line", "test", {{"k", "v"}});
  EXPECT_TRUE(log.flush().has_value());
  const auto crumbs = log.recent_breadcrumbs(10);
  ASSERT_EQ(crumbs.size(), 1u);
  EXPECT_EQ(crumbs[0].message, "console sink line");
}

TEST(Logging, GlobalInstanceIsASingleton) {
  logger_options options = base_options();
  options.ring_capacity = 8;
  logger::set_instance_options(options);
  logger& first = logger::instance();
  logger& second = logger::instance();
  EXPECT_EQ(&first, &second);
  first.info("global instance line", "test");
  const auto crumbs = first.recent_breadcrumbs(10);
  bool found = false;
  for (const auto& rec : crumbs) {
    if (rec.message == "global instance line") {
      found = true;
    }
  }
  EXPECT_TRUE(found);
}

TEST(Logging, LogFileUsesLfLineEndingsOnly) {
  TempDir dir;
  logger_options options = base_options();
  options.file_path = dir.path() / "lf.log";
  logger log(options);
  log.info("first", "test");
  log.info("second", "test");
  ASSERT_TRUE(log.flush().has_value());
  const std::string content = read_file(options.file_path);
  // Binary mode keeps '\n' as one byte on Windows too, so the on-disk
  // size matches the logger's byte counter (no CRLF translation).
  EXPECT_EQ(content.find("\r\n"), std::string::npos);
  EXPECT_EQ(content.find('\r'), std::string::npos);
  EXPECT_FALSE(content.empty());
  EXPECT_EQ(content.back(), '\n');
}

TEST(Logging, FileErrorClearsAfterSuccessfulReopen) {
  TempDir dir;
  const auto subdir = dir.path() / "missing";
  logger_options options = base_options();
  options.file_path = subdir / "app.log";
  logger log(options);
  log.info("before-recovery", "test");
  ASSERT_TRUE(log.flush().has_value());
  ASSERT_TRUE(log.file_error().has_value());
  std::filesystem::create_directories(subdir);
  log.info("recovered-after-transient-failure", "test");
  ASSERT_TRUE(log.flush().has_value());
  EXPECT_FALSE(log.file_error().has_value());
  EXPECT_TRUE(file_contains(options.file_path,
                            "recovered-after-transient-failure"));
}

TEST(Logging, FileOpenFailureDoesNotBreakLogging) {
  TempDir dir;
  logger_options options = base_options();
  // Parent directory does not exist, so the file cannot be opened.
  options.file_path = dir.path() / "missing-dir" / "app.log";
  logger log(options);
  log.info("still logged", "test");
  EXPECT_TRUE(log.flush().has_value());
  const auto crumbs = log.recent_breadcrumbs(10);
  ASSERT_EQ(crumbs.size(), 1u);
  EXPECT_EQ(crumbs[0].message, "still logged");
  EXPECT_TRUE(log.file_error().has_value());
}

TEST(Logging, ConcurrentLoggingKeepsAllRecords) {
  logger_options options = base_options();
  options.ring_capacity = 512;
  logger log(options);
  constexpr int kThreads = 4;
  constexpr int kPerThread = 50;
  std::vector<std::thread> threads;
  threads.reserve(static_cast<std::size_t>(kThreads));
  for (int t = 0; t < kThreads; ++t) {
    threads.emplace_back([&log, t] {
      for (int i = 0; i < kPerThread; ++i) {
        log.info("thread " + std::to_string(t) + " msg " + std::to_string(i),
                 "test");
      }
    });
  }
  for (std::thread& th : threads) {
    th.join();
  }
  EXPECT_TRUE(log.flush().has_value());
  EXPECT_EQ(log.recent_breadcrumbs(1000).size(), 200u);
}

// Moved from the diagnostics suite in Phase 2 (memory_monitor.{hpp,cpp}
// moved to qcore-logging; include path qcore/memory_monitor.hpp unchanged).
TEST(MemoryMonitor, CurrentProcessMemoryOk) {
#if defined(_WIN32) || defined(__linux__)
  const qcore::result<qcore::memory_snapshot> memory =
      qcore::current_process_memory();
  EXPECT_TRUE(memory.has_value());
  if (memory.has_value()) {
    EXPECT_GT(memory.value().working_set_bytes, 0ULL);
    EXPECT_GE(memory.value().peak_working_set_bytes,
              memory.value().working_set_bytes);
    EXPECT_GT(memory.value().private_bytes, 0ULL);
  }
#else
  const qcore::result<qcore::memory_snapshot> memory =
      qcore::current_process_memory();
  EXPECT_FALSE(memory.has_value());
  EXPECT_EQ(memory.error().code, qcore::errors::kUnsupported);
#endif
}

TEST(Logging, LevelNameDefaultsToInfoForUnknownValue) {
  // level_name's default arm returns "info" for out-of-range values.
  EXPECT_EQ(level_name(static_cast<level>(99)), std::string_view{"info"});
}

TEST(Logging, CopyRecentBreadcrumbsEmptyRingReturnsZero) {
  logger log(base_options());
  std::array<breadcrumb_snapshot, 4> snapshots{};
  EXPECT_EQ(log.copy_recent_breadcrumbs(snapshots), 0u);
  // An empty output span is also a clean 0, never a crash.
  EXPECT_EQ(log.copy_recent_breadcrumbs(std::span<breadcrumb_snapshot>{}), 0u);
}

TEST(Logging, CopyRecentBreadcrumbsTruncatesLongMessage) {
  logger log(base_options());
  const std::string long_message(400, 'x');
  log.info(long_message, "test");
  log.info("short", "test");
  std::array<breadcrumb_snapshot, 4> snapshots{};
  ASSERT_EQ(log.copy_recent_breadcrumbs(snapshots), 2u);
  // Oldest first; the 400-char message is truncated to the 255-char
  // capacity (256-byte array minus the NUL terminator).
  EXPECT_EQ(std::string_view(snapshots[0].message).size(), 255u);
  EXPECT_EQ(std::string_view(snapshots[0].message),
            std::string_view(long_message).substr(0, 255));
  EXPECT_EQ(std::string_view(snapshots[0].level), "info");
  EXPECT_EQ(std::string_view(snapshots[0].source), "test");
  EXPECT_FALSE(std::string_view(snapshots[0].timestamp).empty());
  EXPECT_EQ(std::string_view(snapshots[1].message), "short");
}

TEST(Logging, RingCapacityZeroStoresNothing) {
  logger_options options = base_options();
  options.ring_capacity = 0;
  logger log(options);
  log.info("nowhere to store", "test");
  EXPECT_TRUE(log.recent_breadcrumbs(10).empty());
}

TEST(Logging, EmptySecretIsIgnored) {
  logger_options options = base_options();
  logger log(options);
  log.add_secret("");
  log.info("plain message", "test");
  const auto crumbs = log.recent_breadcrumbs(10);
  ASSERT_EQ(crumbs.size(), 1u);
  EXPECT_EQ(crumbs[0].message, "plain message");
}

TEST(Logging, SetMinLevelToFatalFiltersEverythingBelow) {
  logger_options options = base_options();
  options.min_level = level::trace;
  logger log(options);
  log.set_min_level(level::fatal);
  log.info("dropped info", "test");
  log.warning("dropped warning", "test");
  log.error("dropped error", "test");
  log.fatal("kept fatal", "test");
  const auto crumbs = log.recent_breadcrumbs(10);
  ASSERT_EQ(crumbs.size(), 1u);
  EXPECT_EQ(crumbs[0].message, "kept fatal");
  EXPECT_EQ(crumbs[0].severity, level::fatal);
}

TEST(Logging, DroppedCountIsZeroWithoutFilePressure) {
  logger log(base_options());
  log.info("no file sink, nothing can be dropped", "test");
  EXPECT_EQ(log.dropped_count(), 0u);
}

TEST(Logging, RotatesFilesInNonAsciiArabicDirectory) {
  TempDir dir;
  const std::filesystem::path arabic_dir =
      dir.path() / std::filesystem::path(std::u8string(u8"سجل_التطبيق"));
  std::error_code ec;
  ASSERT_TRUE(std::filesystem::create_directories(arabic_dir, ec));
  ASSERT_FALSE(ec);

  const std::filesystem::path log_path = arabic_dir / "app.log";
  logger_options options = base_options();
  options.file_path = log_path;
  options.max_file_bytes = 128;
  options.max_rotated_files = 2;

  {
    logger log(options);
    for (int i = 0; i < 12; ++i) {
      log.info("rotation payload line " + std::to_string(i) +
                   " with enough text to exceed the small rotation limit",
               "test");
    }
    EXPECT_TRUE(log.flush().has_value());
    EXPECT_FALSE(log.file_error().has_value())
        << log.file_error().value_or("");
  }

  std::filesystem::path rotated1 = log_path;
  rotated1 += ".1";
  std::filesystem::path rotated2 = log_path;
  rotated2 += ".2";
  EXPECT_TRUE(std::filesystem::exists(log_path, ec));
  EXPECT_TRUE(std::filesystem::exists(rotated1, ec));
  EXPECT_TRUE(std::filesystem::exists(rotated2, ec));
}

TEST(Logging, CopyRecentBreadcrumbsIfConstructedMatchesGlobalInstance) {
  std::array<qcore::logging::breadcrumb_snapshot, 8> empty_check{};
  EXPECT_EQ(logger::copy_recent_breadcrumbs_if_constructed({}), 0u);

  logger::instance().info("f18-if-constructed-marker", "f18-test");
  const std::size_t copied =
      logger::copy_recent_breadcrumbs_if_constructed(empty_check);
  ASSERT_GT(copied, 0u);
  bool found = false;
  for (std::size_t i = 0; i < copied; ++i) {
    if (std::string_view(empty_check[i].message) ==
        "f18-if-constructed-marker") {
      found = true;
      break;
    }
  }
  EXPECT_TRUE(found);
}

}  // namespace
