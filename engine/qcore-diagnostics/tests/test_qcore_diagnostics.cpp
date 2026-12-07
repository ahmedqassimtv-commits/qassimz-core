// Real GoogleTest suite for qcore-diagnostics (Phase 2).
// No placeholders, no skipped tests: every test asserts real behaviour.
// NOTE: no test crashes the process. Install/uninstall is exercised, the
// deliberate crash is exercised only by the separate qcore-crash-test
// executable (run by the dedicated CI job with verify_crash.ps1).
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "crash_format.hpp"
#include "gtest/gtest.h"
#include "qcore/diagnostics.hpp"
#include "qcore/path_text.hpp"

namespace {

std::filesystem::path make_temp_dir(const std::string& name) {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / ("qcore-diagnostics-" + name);
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::filesystem::create_directories(dir);
  return dir;
}

void remove_temp_dir(const std::filesystem::path& dir) {
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
}

std::string read_file(const std::filesystem::path& path) {
  std::ifstream in(path, std::ios::in);
  std::stringstream buffer;
  buffer << in.rdbuf();
  return buffer.str();
}

TEST(CaptureStackTrace, ReturnsNonEmpty) {
  const std::vector<qcore::diagnostics::stack_frame> frames =
      qcore::diagnostics::capture_stack_trace();
  EXPECT_FALSE(frames.empty());
#if defined(_WIN32)
  // The calling test's frame must resolve: its (undecorated) name contains
  // "TestBody" for every TEST() body.
  bool found_test_body = false;
  for (const qcore::diagnostics::stack_frame& frame : frames) {
    if (frame.function.find("TestBody") != std::string::npos) {
      found_test_body = true;
      break;
    }
  }
  EXPECT_TRUE(found_test_body);
#endif
  for (const qcore::diagnostics::stack_frame& frame : frames) {
    EXPECT_FALSE(frame.address.empty());
  }
}

TEST(WriteCrashReport, WritesJsonWithSetFields) {
  const std::filesystem::path dir = make_temp_dir("write-report");
  const std::filesystem::path path = dir / "report.json";

  qcore::diagnostics::crash_report report;
  report.version = "9.9.9";
  report.git_commit = "deadbee";
  report.build_type = "Release";
  report.compiler = "TestCompiler 1.0";
  report.exception_code_hex = "0xC0000005";
  report.exception_address = "0x00007FF600001234";
  report.module_base = "0x00007FF600000000";
  report.stack_trace.push_back(qcore::diagnostics::stack_frame{
      "0x00007FF600001234",
      "qcore::diagnostics::test::deliberate_null_crash", "crash_test.cpp", 42});
  qcore::logging::record crumb;
  crumb.timestamp_text = "2026-11-29T12:00:00Z";
  crumb.severity = qcore::logging::level::info;
  crumb.source = "crash-test";
  crumb.message = "crash-test-start";
  report.breadcrumbs.push_back(crumb);
  report.memory.working_set_bytes = 123456;
  report.memory.private_bytes = 65432;
  report.memory.peak_working_set_bytes = 234567;
  report.timestamp = "2026-11-29T12:00:00Z";

  const qcore::result<void> written =
      qcore::diagnostics::write_crash_report(path, report);
  EXPECT_TRUE(written.has_value());
  if (written.has_value()) {
    const std::string json = read_file(path);
    EXPECT_FALSE(json.empty());
    EXPECT_NE(json.find("\"version\": \"9.9.9\""), std::string::npos);
    EXPECT_NE(json.find("\"exception_code\": \"0xC0000005\""), std::string::npos);
    EXPECT_NE(json.find("deliberate_null_crash"), std::string::npos);
    EXPECT_NE(json.find("crash-test-start"), std::string::npos);
    EXPECT_NE(json.find("\"working_set_bytes\": 123456"), std::string::npos);
  }

  remove_temp_dir(dir);
}

TEST(WriteCrashReport, MissingDirectoryReturnsError) {
  const std::filesystem::path dir = make_temp_dir("write-report-missing");
  const std::filesystem::path path = dir / "no-such-dir" / "report.json";
  qcore::diagnostics::crash_report report;
  const qcore::result<void> written =
      qcore::diagnostics::write_crash_report(path, report);
  EXPECT_FALSE(written.has_value());
  if (!written.has_value()) {
    EXPECT_EQ(written.error().code, qcore::errors::kIoError);
  }
  remove_temp_dir(dir);
}

TEST(CrashHandler, InstallUninstall) {
#if defined(_WIN32)
  const std::filesystem::path dir = make_temp_dir("install");
  qcore::diagnostics::crash_handler_options options;
  options.dump_directory = dir;
  const qcore::result<void> installed =
      qcore::diagnostics::install_crash_handler(options);
  EXPECT_TRUE(installed.has_value());
  qcore::diagnostics::uninstall_crash_handler();
  // Re-installing proves uninstall restored the previous filter and the
  // backend's state (no crash is triggered anywhere in this test).
  const qcore::result<void> reinstalled =
      qcore::diagnostics::install_crash_handler(options);
  EXPECT_TRUE(reinstalled.has_value());
  qcore::diagnostics::uninstall_crash_handler();
  remove_temp_dir(dir);
#else
  const std::filesystem::path dir = make_temp_dir("install");
  qcore::diagnostics::crash_handler_options options;
  options.dump_directory = dir;
  const qcore::result<void> installed =
      qcore::diagnostics::install_crash_handler(options);
  EXPECT_FALSE(installed.has_value());
  if (!installed.has_value()) {
    EXPECT_EQ(installed.error().code, qcore::errors::kUnsupported);
  }
  remove_temp_dir(dir);
#endif
}

TEST(CaptureStackTrace, RespectsMaxFrames) {
  EXPECT_TRUE(qcore::diagnostics::capture_stack_trace(0).empty());
  const std::vector<qcore::diagnostics::stack_frame> three =
      qcore::diagnostics::capture_stack_trace(3);
  EXPECT_LE(three.size(), 3u);
#if defined(_WIN32) || defined(__linux__)
  EXPECT_FALSE(three.empty());
  const std::vector<qcore::diagnostics::stack_frame> one =
      qcore::diagnostics::capture_stack_trace(1);
  EXPECT_EQ(one.size(), 1u);
#endif
}

TEST(WriteCrashReport, EscapesSpecialCharactersInJson) {
  const std::filesystem::path dir = make_temp_dir("write-report-escaping");
  const std::filesystem::path path = dir / "report.json";

  qcore::diagnostics::crash_report report;
  report.version = "1.0\"quoted\" \\ backslash";
  report.git_commit = "abc\ndef\tghi";
  report.build_type = "Release";
  // UTF-8 bytes pass through unescaped (see append_json_string).
  report.compiler = "Test\xD9\x82\xD8\xA7\xD8\xB3\xD9\x85";
  report.exception_code_hex = "0xC0000005";
  report.stack_trace.push_back(qcore::diagnostics::stack_frame{
      "0x00007FF600001234", "func\"with\x01" "control", "file\\name.cpp", 7});
  qcore::logging::record crumb;
  crumb.timestamp_text = "2026-11-29T12:00:00Z";
  crumb.severity = qcore::logging::level::info;
  crumb.source = "src\tsrc";
  crumb.message = "line1\nline2";
  report.breadcrumbs.push_back(crumb);
  report.timestamp = "2026-11-29T12:00:00Z";

  const qcore::result<void> written =
      qcore::diagnostics::write_crash_report(path, report);
  ASSERT_TRUE(written.has_value());
  const std::string json = read_file(path);
  EXPECT_FALSE(json.empty());
  // Quote and backslash are backslash-escaped; newline/tab use short escapes.
  EXPECT_NE(json.find("\\\"quoted\\\""), std::string::npos);
  EXPECT_NE(json.find("\\\\ backslash"), std::string::npos);
  EXPECT_NE(json.find("abc\\ndef\\tghi"), std::string::npos);
  EXPECT_NE(json.find("line1\\nline2"), std::string::npos);
  // Other control characters use \u00XX (lowercase hex).
  EXPECT_NE(json.find("\\u0001"), std::string::npos);
  // No raw control bytes survive in the file (structural newlines aside,
  // the writer emits no raw tab or control characters).
  EXPECT_EQ(json.find('\x01'), std::string::npos);
  EXPECT_EQ(json.find('\t'), std::string::npos);
  // UTF-8 passes through byte-for-byte.
  EXPECT_NE(json.find("\xD9\x82\xD8\xA7\xD8\xB3\xD9\x85"), std::string::npos);

  remove_temp_dir(dir);
}

TEST(WriteCrashReport, EmptyStackAndBreadcrumbsStillWriteValidJson) {
  const std::filesystem::path dir = make_temp_dir("write-report-empty");
  const std::filesystem::path path = dir / "report.json";

  qcore::diagnostics::crash_report report;
  report.version = "0.0.1";
  report.timestamp = "2026-11-29T12:00:00Z";

  const qcore::result<void> written =
      qcore::diagnostics::write_crash_report(path, report);
  ASSERT_TRUE(written.has_value());
  const std::string json = read_file(path);
  EXPECT_FALSE(json.empty());
  EXPECT_NE(json.find("\"version\": \"0.0.1\""), std::string::npos);
  // Expectation updated (v0.2.1): empty arrays now render as "[]"
  // (the previous writer emitted "[  ]" via its closing-indent path).
  EXPECT_NE(json.find("\"stack_trace\": []"), std::string::npos);
  EXPECT_NE(json.find("\"breadcrumbs\": []"), std::string::npos);
  EXPECT_NE(json.find("\"working_set_bytes\": 0"), std::string::npos);

  remove_temp_dir(dir);
}

TEST(WriteCrashReport, BreadcrumbsAreRedactedInJson) {
  // End-to-end fail-closed check: a secret logged through the global
  // logger must not reach the JSON report (redaction happens in log(),
  // before the record ever reaches the ring buffer or the report).
  const std::string secret = "CRASH-REPORT-SECRET-7f3a";
  qcore::logging::logger::instance().add_secret(secret);
  qcore::logging::logger::instance().error(
      "context includes " + secret, "crash",
      {{"password", secret}, {"detail", "plain value"}});

  const std::filesystem::path dir = make_temp_dir("write-report-redacted");
  const std::filesystem::path path = dir / "report.json";

  qcore::diagnostics::crash_report report;
  report.version = "9.9.9";
  report.timestamp = "2026-11-29T12:00:00Z";
  report.breadcrumbs =
      qcore::logging::logger::instance().recent_breadcrumbs(32);

  const qcore::result<void> written =
      qcore::diagnostics::write_crash_report(path, report);
  ASSERT_TRUE(written.has_value());
  const std::string json = read_file(path);
  EXPECT_EQ(json.find(secret), std::string::npos)
      << "secret leaked into the crash report JSON";
  EXPECT_NE(json.find("[REDACTED]"), std::string::npos);
  // NOTE: breadcrumb *fields* are not part of the report schema — only
  // timestamp/level/source/message are serialized — so the field value
  // "plain value" must not appear either.
  EXPECT_EQ(json.find("plain value"), std::string::npos);

  remove_temp_dir(dir);
}

TEST(CrashHandler, DoubleInstallReturnsError) {
  const std::filesystem::path dir = make_temp_dir("double-install");
  qcore::diagnostics::crash_handler_options options;
  options.dump_directory = dir;
#if defined(_WIN32)
  const qcore::result<void> first =
      qcore::diagnostics::install_crash_handler(options);
  EXPECT_TRUE(first.has_value());
  if (first.has_value()) {
    const qcore::result<void> second =
        qcore::diagnostics::install_crash_handler(options);
    EXPECT_FALSE(second.has_value());
    if (!second.has_value()) {
      EXPECT_EQ(second.error().code, qcore::errors::kInvalidArgument);
    }
  }
  qcore::diagnostics::uninstall_crash_handler();
  // After uninstall, installing again works.
  const qcore::result<void> third =
      qcore::diagnostics::install_crash_handler(options);
  EXPECT_TRUE(third.has_value());
  qcore::diagnostics::uninstall_crash_handler();
#else
  // No install state exists off Windows: every install is kUnsupported.
  const qcore::result<void> first =
      qcore::diagnostics::install_crash_handler(options);
  EXPECT_FALSE(first.has_value());
  if (!first.has_value()) {
    EXPECT_EQ(first.error().code, qcore::errors::kUnsupported);
  }
  const qcore::result<void> second =
      qcore::diagnostics::install_crash_handler(options);
  EXPECT_FALSE(second.has_value());
  if (!second.has_value()) {
    EXPECT_EQ(second.error().code, qcore::errors::kUnsupported);
  }
#endif
  remove_temp_dir(dir);
}

TEST(CrashHandler, UninstallWithoutInstallIsSafe) {
  qcore::diagnostics::uninstall_crash_handler();
  qcore::diagnostics::uninstall_crash_handler();
  // State is intact afterwards: install still behaves as before.
  const std::filesystem::path dir = make_temp_dir("uninstall-noop");
  qcore::diagnostics::crash_handler_options options;
  options.dump_directory = dir;
#if defined(_WIN32)
  const qcore::result<void> installed =
      qcore::diagnostics::install_crash_handler(options);
  EXPECT_TRUE(installed.has_value());
  qcore::diagnostics::uninstall_crash_handler();
#else
  const qcore::result<void> installed =
      qcore::diagnostics::install_crash_handler(options);
  EXPECT_FALSE(installed.has_value());
  if (!installed.has_value()) {
    EXPECT_EQ(installed.error().code, qcore::errors::kUnsupported);
  }
#endif
  remove_temp_dir(dir);
}

TEST(CrashHandler, InstallWithEmptyDumpDirectoryReturnsError) {
  qcore::diagnostics::crash_handler_options options;
  options.dump_directory = "";
  const qcore::result<void> installed =
      qcore::diagnostics::install_crash_handler(options);
  EXPECT_FALSE(installed.has_value());
  if (!installed.has_value()) {
#if defined(_WIN32)
    EXPECT_EQ(installed.error().code, qcore::errors::kInvalidArgument);
#else
    EXPECT_EQ(installed.error().code, qcore::errors::kUnsupported);
#endif
  }
  qcore::diagnostics::uninstall_crash_handler();
}

// ---------------------------------------------------------------------------
// v0.2.1 crash-handler hardening: re-entrancy guard, fixed-buffer
// writer, schema parity between the two writers, dump_written.
// ---------------------------------------------------------------------------

TEST(ReentrancyGuard, FirstEntrySucceedsSecondFailsResetRestores) {
  qcore::diagnostics::detail::reentrancy_guard guard;
  EXPECT_TRUE(guard.try_enter());
  EXPECT_FALSE(guard.try_enter());
  EXPECT_FALSE(guard.try_enter());
  guard.reset();
  EXPECT_TRUE(guard.try_enter());
  EXPECT_FALSE(guard.try_enter());
}

TEST(WriteCrashReport, DumpWrittenTrueAndFalseRender) {
  const std::filesystem::path dir = make_temp_dir("dump-written");
  qcore::diagnostics::crash_report report;
  report.version = "0.2.1";
  report.timestamp = "2026-12-02T00:00:00Z";

  report.dump_written = true;
  const std::filesystem::path true_path = dir / "true.json";
  ASSERT_TRUE(
      qcore::diagnostics::write_crash_report(true_path, report).has_value());
  EXPECT_NE(read_file(true_path).find("\"dump_written\": true"),
            std::string::npos);

  report.dump_written = false;
  const std::filesystem::path false_path = dir / "false.json";
  ASSERT_TRUE(
      qcore::diagnostics::write_crash_report(false_path, report).has_value());
  EXPECT_NE(read_file(false_path).find("\"dump_written\": false"),
            std::string::npos);
  remove_temp_dir(dir);
}

namespace {

// Bounded copy into a fixed char array (strncpy is deprecated on
// MSVC and fails the tidy gate).
template <std::size_t N>
void copy_text(char (&dest)[N], std::string_view value) {
  const std::size_t count = std::min(value.size(), N - 1);
  const char* source = value.data();
  if (source != nullptr && count > 0) {
    std::memcpy(dest, source, count);
  }
  dest[count] = '\0';
}

// Extracts the top-level JSON keys in order (depth-1 "key": tokens,
// string contents skipped). Used by the schema-parity test.
std::vector<std::string> top_level_keys(const std::string& json) {
  std::vector<std::string> keys;
  int depth = 0;
  bool in_string = false;
  bool escaped = false;
  std::string current;
  for (std::size_t i = 0; i < json.size(); ++i) {
    const char c = json[i];
    if (in_string) {
      if (escaped) {
        escaped = false;
        current += c;
      } else if (c == '\\') {
        escaped = true;
      } else if (c == '"') {
        in_string = false;
        if (depth == 1) {
          std::size_t j = i + 1;
          while (j < json.size() && (json[j] == ' ' || json[j] == '\t')) {
            ++j;
          }
          if (j < json.size() && json[j] == ':') {
            keys.push_back(current);
          }
        }
        current.clear();
      } else {
        current += c;
      }
      continue;
    }
    if (c == '"') {
      in_string = true;
      current.clear();
    } else if (c == '{' || c == '[') {
      ++depth;
    } else if (c == '}' || c == ']') {
      --depth;
    }
  }
  return keys;
}

qcore::diagnostics::detail::fixed_crash_data make_fixed_data() {
  qcore::diagnostics::detail::fixed_crash_data data;
  data.version = "0.2.1";
  data.git_commit = "abc123";
  data.build_type = "Release";
  data.compiler = "MSVC 19.52";
  data.exception_code_value = 0xC0000005U;
  data.exception_address = 0x00007FF612345678ULL;
  data.module_base = 0x00007FF600000000ULL;
  data.dump_written = true;
  data.breadcrumbs_available = true;
  data.pid = 4242;
  qcore::diagnostics::detail::format_timestamp_utc(
      data.timestamp,
      qcore::diagnostics::detail::utc_timestamp_parts{2026, 12, 2, 3, 4, 5});
  data.working_set_bytes = 1000;
  data.private_bytes = 2000;
  data.peak_working_set_bytes = 3000;
  return data;
}

}  // namespace

TEST(CrashSchemaParity, FixedAndPublicWritersEmitIdenticalKeysInOrder) {
  // Fixed-buffer writer (the filter's writer).
  std::array<qcore::diagnostics::detail::fixed_frame, 1> frames{};
  frames[0].address = 0x00007FF612345678ULL;
  copy_text(frames[0].function, "deliberate_null_crash");
  copy_text(frames[0].file, "diagnostics.cpp");
  frames[0].line = 42;
  std::array<qcore::logging::breadcrumb_snapshot, 1> crumbs{};
  copy_text(crumbs[0].timestamp, "2026-12-02T03:04:05Z");
  copy_text(crumbs[0].level, "info");
  copy_text(crumbs[0].source, "crash-test");
  copy_text(crumbs[0].message, "crash-test-crashing");
  qcore::diagnostics::detail::fixed_crash_data fixed = make_fixed_data();
  fixed.frames = frames;
  fixed.breadcrumbs = crumbs;
  // Heap, not stack: a 64 KiB stack array trips MSVC /analyze C6262
  // (PR D — the analyze log goes to zero warnings project-wide).
  const auto buffer = std::make_unique<std::array<char, 65536>>();
  const std::size_t length =
      qcore::diagnostics::detail::format_crash_report_fixed(
          std::span<char>(*buffer), fixed);
  const std::string fixed_json(buffer->data(), length);

  // Public writer with the equivalent report.
  const std::filesystem::path dir = make_temp_dir("schema-parity");
  qcore::diagnostics::crash_report report;
  report.version = "0.2.1";
  report.git_commit = "abc123";
  report.build_type = "Release";
  report.compiler = "MSVC 19.52";
  report.exception_code_hex = "0xC0000005";
  report.exception_address = "0x00007FF612345678";
  report.module_base = "0x00007FF600000000";
  report.dump_written = true;
  report.breadcrumbs_available = true;
  report.pid = 4242;
  report.timestamp = "2026-12-02T03:04:05Z";
  report.memory.working_set_bytes = 1000;
  report.memory.private_bytes = 2000;
  report.memory.peak_working_set_bytes = 3000;
  qcore::diagnostics::stack_frame frame;
  frame.address = "0x00007FF612345678";
  frame.function = "deliberate_null_crash";
  frame.file = "diagnostics.cpp";
  frame.line = 42;
  report.stack_trace.push_back(frame);
  qcore::logging::record crumb;
  crumb.timestamp_text = "2026-12-02T03:04:05Z";
  crumb.severity = qcore::logging::level::info;
  crumb.source = "crash-test";
  crumb.message = "crash-test-crashing";
  report.breadcrumbs.push_back(crumb);
  const std::filesystem::path path = dir / "report.json";
  ASSERT_TRUE(
      qcore::diagnostics::write_crash_report(path, report).has_value());
  const std::string public_json = read_file(path);

  EXPECT_EQ(top_level_keys(fixed_json), top_level_keys(public_json));
  // The new v0.2.1 fields are present in both.
  for (const std::string& json : {fixed_json, public_json}) {
    EXPECT_NE(json.find("\"dump_written\": true"), std::string::npos);
    EXPECT_NE(json.find("\"report_truncated\": false"), std::string::npos);
    EXPECT_NE(json.find("\"breadcrumbs_available\": true"), std::string::npos);
    EXPECT_NE(json.find("\"pid\": 4242"), std::string::npos);
  }
  remove_temp_dir(dir);
}

TEST(FixedCrashWriter, TruncationKeepsCoreFieldsAndValidClose) {
  // Heap, not stack: 64 fixed_frames are ~34 KiB on the stack and
  // trip MSVC /analyze C6262 (PR D).
  const auto frames = std::make_unique<
      std::array<qcore::diagnostics::detail::fixed_frame, 64>>();
  for (auto& frame : *frames) {
    frame.address = 0x00007FF612345678ULL;
    std::memset(frame.function, 'f', sizeof(frame.function) - 1);
    std::memset(frame.file, 'p', sizeof(frame.file) - 1);
    frame.line = 7;
  }
  qcore::diagnostics::detail::fixed_crash_data fixed = make_fixed_data();
  fixed.frames = std::span<const qcore::diagnostics::detail::fixed_frame>(
      frames->data(), frames->size());
  // A buffer far too small for 64 fat frames: core fields must
  // survive, report_truncated must flip, JSON must still close.
  std::array<char, 4096> small{};
  const std::size_t length =
      qcore::diagnostics::detail::format_crash_report_fixed(
          std::span<char>(small), fixed);
  const std::string json(small.data(), length);
  EXPECT_NE(json.find("\"dump_written\": true"), std::string::npos);
  EXPECT_NE(json.find("\"report_truncated\": true"), std::string::npos);
  EXPECT_NE(json.find("\"pid\": 4242"), std::string::npos);
  EXPECT_NE(json.find("\"working_set_bytes\": 1000"), std::string::npos);
  ASSERT_GE(json.size(), 4u);
  EXPECT_EQ(json.substr(json.size() - 4), "]\n}\n");
}

TEST(FixedCrashWriter, TimestampFormatsManually) {
  char out[32] = {};
  qcore::diagnostics::detail::format_timestamp_utc(
      out, qcore::diagnostics::detail::utc_timestamp_parts{2026, 12, 2, 3, 4,
                                                           5});
  EXPECT_EQ(std::string_view(out), "2026-12-02T03:04:05Z");
}

// DIAG-01 (defect sweep Commit 3): pruning keeps the newest
// max_dump_files dump/report pairs and removes the oldest pairs.
TEST(DumpRetention, PrunesOldest) {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "qcore-diag-retention";
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  ASSERT_TRUE(std::filesystem::create_directories(dir, ec));
  const auto base_time = std::filesystem::file_time_type::clock::now() -
                         std::chrono::hours(10);
  for (int i = 1; i <= 5; ++i) {
    const std::string stem = "qcore-crash-" + std::to_string(i * 100);
    for (const char* ext : {".dmp", ".json"}) {
      const std::filesystem::path file = dir / (stem + ext);
      std::ofstream out(file);
      out << "x";
      out.close();
      std::filesystem::last_write_time(
          file, base_time + std::chrono::hours(i), ec);
      ASSERT_FALSE(ec) << ec.message();
    }
  }
  // An unrelated file and a different prefix must survive pruning.
  std::ofstream(dir / "keep.txt") << "x";
  std::ofstream(dir / "other-1.dmp") << "x";

  const std::size_t removed =
      qcore::diagnostics::detail::prune_old_dumps(dir, "qcore-crash", 3);
  EXPECT_EQ(removed, 2U);
  EXPECT_FALSE(std::filesystem::exists(dir / "qcore-crash-100.dmp"));
  EXPECT_FALSE(std::filesystem::exists(dir / "qcore-crash-100.json"));
  EXPECT_FALSE(std::filesystem::exists(dir / "qcore-crash-200.dmp"));
  EXPECT_FALSE(std::filesystem::exists(dir / "qcore-crash-200.json"));
  EXPECT_TRUE(std::filesystem::exists(dir / "qcore-crash-300.dmp"));
  EXPECT_TRUE(std::filesystem::exists(dir / "qcore-crash-500.json"));
  EXPECT_TRUE(std::filesystem::exists(dir / "keep.txt"));
  EXPECT_TRUE(std::filesystem::exists(dir / "other-1.dmp"));
  // Under the cap now: a second prune removes nothing.
  EXPECT_EQ(qcore::diagnostics::detail::prune_old_dumps(dir, "qcore-crash", 3),
            0U);
  // max_files == 0 disables pruning entirely.
  EXPECT_EQ(qcore::diagnostics::detail::prune_old_dumps(dir, "qcore-crash", 0),
            0U);
  std::filesystem::remove_all(dir, ec);
}

#ifdef _WIN32
// DIAG-02 (defect sweep Commit 3): install error paths format the
// dump directory into the error message. With an Arabic folder name
// the old path.string() threw std::system_error (ANSI code page);
// path_to_utf8 must not throw, and the message carries the path.
TEST(CrashHandler, ArabicDumpDirectoryErrorDoesNotThrow) {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "qcore-diag-arabic";
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  ASSERT_TRUE(std::filesystem::create_directories(dir, ec));
  // A regular FILE where the dump directory should be: install hits
  // the "not a directory" error, which formats the path.
  const std::filesystem::path not_a_dir =
      dir / std::filesystem::path(u8"\u0645\u062c\u0644\u062f");
  std::ofstream(not_a_dir) << "x";
  qcore::diagnostics::crash_handler_options options;
  options.dump_directory = not_a_dir;
  qcore::result<void> installed = qcore::result<void>::ok();
  EXPECT_NO_THROW(installed = qcore::diagnostics::install_crash_handler(
                      options));
  ASSERT_FALSE(installed.has_value());
  EXPECT_NE(installed.error().message.find(
                qcore::path_to_utf8(not_a_dir.filename())),
            std::string::npos);
  std::filesystem::remove_all(dir, ec);
}
#endif

TEST(FixedCrashWriter, RawAddressOnlyFramesFormatForOfflineSymbolization) {
  // L-16: when the crash filter cannot acquire g_dbghelp_lock, each
  // fixed_frame carries only its raw address (empty function/file,
  // line == 0), paired with the top-level module_base for offline
  // symbolization.
  std::array<qcore::diagnostics::detail::fixed_frame, 2> frames{};
  frames[0].address = 0x00007FF600001234ULL;
  frames[1].address = 0x00007FF600005678ULL;

  qcore::diagnostics::detail::fixed_crash_data data{};
  data.version = "1.0.0";
  data.git_commit = "abc1234";
  data.build_type = "Release";
  data.compiler = "MSVC";
  data.exception_code_value = 0xC0000005U;
  data.exception_address = 0x00007FF600001234ULL;
  data.module_base = 0x00007FF600000000ULL;
  data.frames = std::span<const qcore::diagnostics::detail::fixed_frame>(
      frames.data(), frames.size());

  std::array<char, 4096> buffer{};
  const std::size_t len =
      qcore::diagnostics::detail::format_crash_report_fixed(buffer, data);
  ASSERT_GT(len, 0U);
  const std::string json(buffer.data(), len);
  EXPECT_NE(json.find("\"module_base\": \"0x00007FF600000000\""),
            std::string::npos);
  EXPECT_NE(json.find("\"address\": \"0x00007FF600001234\""),
            std::string::npos);
  EXPECT_NE(json.find("\"address\": \"0x00007FF600005678\""),
            std::string::npos);
  EXPECT_NE(json.find("\"function\": \"\""), std::string::npos);
  EXPECT_NE(json.find("\"file\": \"\""), std::string::npos);
  EXPECT_NE(json.find("\"line\": 0"), std::string::npos);
}

}  // namespace
