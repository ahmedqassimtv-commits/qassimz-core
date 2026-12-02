// Real GoogleTest suite for qcore-diagnostics (Phase 2).
// No placeholders, no skipped tests: every test asserts real behaviour.
// NOTE: no test crashes the process. Install/uninstall is exercised, the
// deliberate crash is exercised only by the separate qcore-crash-test
// executable (run by the dedicated CI job with verify_crash.ps1).
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "qcore/diagnostics.hpp"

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

}  // namespace
