// Unit tests for ORDER 54 Stage 1C command-line parsing and safe read-only
// document opening.
#include <gtest/gtest.h>

#include <array>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "command_line.hpp"
#include "qcore/host/activation.hpp"
#include "qcore/path_text.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

namespace {

using qassimz::host_app::kMaxCommandLinePathChars;
using qassimz::host_app::parse_command_line_args;

TEST(HostCommandLine, EmptyArgsReturnsNoDocument) {
  const std::array<std::string_view, 0> args{};
  const auto res = parse_command_line_args(args);
  ASSERT_TRUE(res.has_value());
  EXPECT_FALSE(res.value().has_value());
}

TEST(HostCommandLine, AcceptsOpenFlagWithAbsolutePath) {
  const std::array<std::string_view, 2> args{"--open",
                                             "C:\\Users\\demo\\report.qdt"};
  const auto res = parse_command_line_args(args);
  ASSERT_TRUE(res.has_value());
  ASSERT_TRUE(res.value().has_value());
  EXPECT_EQ(res.value().value_or(""), "C:\\Users\\demo\\report.qdt");
}

TEST(HostCommandLine, AcceptsBareAbsolutePath) {
  const std::array<std::string_view, 1> args{"D:/work/design.qdt"};
  const auto res = parse_command_line_args(args);
  ASSERT_TRUE(res.has_value());
  ASSERT_TRUE(res.value().has_value());
  EXPECT_EQ(res.value().value_or(""), "D:/work/design.qdt");
}

TEST(HostCommandLine, RejectsRelativePath) {
  const std::array<std::string_view, 2> args{"--open", "docs\\report.qdt"};
  const auto res = parse_command_line_args(args);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, qcore::host::kActivationBadPath);
}

TEST(HostCommandLine, RejectsDriveRelativeAndRootedWithoutDrive) {
  const std::array<std::string_view, 1> drive_rel{"C:report.qdt"};
  const auto r1 = parse_command_line_args(drive_rel);
  ASSERT_FALSE(r1.has_value());
  EXPECT_EQ(r1.error().code, qcore::host::kActivationBadPath);

  const std::array<std::string_view, 1> no_drive{"\\report.qdt"};
  const auto r2 = parse_command_line_args(no_drive);
  ASSERT_FALSE(r2.has_value());
  EXPECT_EQ(r2.error().code, qcore::host::kActivationBadPath);
}

TEST(HostCommandLine, RejectsEmptyPath) {
  const std::array<std::string_view, 2> open_empty{"--open", ""};
  const auto r1 = parse_command_line_args(open_empty);
  ASSERT_FALSE(r1.has_value());
  EXPECT_EQ(r1.error().code, qcore::host::kActivationBadPath);

  const std::array<std::string_view, 1> bare_empty{""};
  const auto r2 = parse_command_line_args(bare_empty);
  ASSERT_FALSE(r2.has_value());
  EXPECT_EQ(r2.error().code, qcore::host::kActivationBadPath);
}

TEST(HostCommandLine, RejectsPathOver4096Characters) {
  const std::string exact =
      "C:\\" + std::string(kMaxCommandLinePathChars - 3, 'a');
  const std::array<std::string_view, 1> ok_args{exact};
  const auto ok_res = parse_command_line_args(ok_args);
  ASSERT_TRUE(ok_res.has_value());
  ASSERT_TRUE(ok_res.value().has_value());

  const std::string too_long =
      "C:\\" + std::string(kMaxCommandLinePathChars - 2, 'a');
  const std::array<std::string_view, 1> bad_args{too_long};
  const auto bad_res = parse_command_line_args(bad_args);
  ASSERT_FALSE(bad_res.has_value());
  EXPECT_EQ(bad_res.error().code, qcore::host::kActivationBadPath);
}

TEST(HostCommandLine, RejectsDevicePaths) {
  const std::array<std::string_view, 3> cases{
      "\\\\?\\C:\\doc.qdt",
      "\\\\.\\PhysicalDrive0",
      "\\??\\C:\\doc.qdt",
  };
  for (const std::string_view candidate : cases) {
    const std::array<std::string_view, 2> args{"--open", candidate};
    const auto res = parse_command_line_args(args);
    ASSERT_FALSE(res.has_value()) << candidate;
    EXPECT_EQ(res.error().code, qcore::host::kActivationBadPath) << candidate;
  }
}

TEST(HostCommandLine, RejectsUncPaths) {
  const std::array<std::string_view, 2> cases{
      "\\\\server\\share\\doc.qdt",
      "//server/share/doc.qdt",
  };
  for (const std::string_view candidate : cases) {
    const std::array<std::string_view, 1> args{candidate};
    const auto res = parse_command_line_args(args);
    ASSERT_FALSE(res.has_value()) << candidate;
    EXPECT_EQ(res.error().code, qcore::host::kActivationBadPath) << candidate;
  }
}

TEST(HostCommandLine, RejectsControlCharacters) {
  const std::array<std::string_view, 3> cases{
      "C:\\docs\\bad\nname.qdt",
      "C:\\docs\\bad\tname.qdt",
      "C:\\docs\\bad\x7Fname.qdt",
  };
  for (const std::string_view candidate : cases) {
    const std::array<std::string_view, 2> args{"--open", candidate};
    const auto res = parse_command_line_args(args);
    ASSERT_FALSE(res.has_value());
    EXPECT_EQ(res.error().code, qcore::host::kActivationBadPath);
  }
}

TEST(HostCommandLine, IgnoresUnknownFlagsAndExtraArguments) {
  const std::array<std::string_view, 1> unknown_flag{"--unknown"};
  const auto r1 = parse_command_line_args(unknown_flag);
  ASSERT_TRUE(r1.has_value());
  EXPECT_FALSE(r1.value().has_value());

  const std::array<std::string_view, 1> dangling_open{"--open"};
  const auto r2 = parse_command_line_args(dangling_open);
  ASSERT_TRUE(r2.has_value());
  EXPECT_FALSE(r2.value().has_value());

  const std::array<std::string_view, 2> unknown_pair{"--other", "C:\\doc.qdt"};
  const auto r3 = parse_command_line_args(unknown_pair);
  ASSERT_TRUE(r3.has_value());
  EXPECT_FALSE(r3.value().has_value());

  const std::array<std::string_view, 3> extra_args{"--open", "C:\\a.qdt",
                                                   "C:\\b.qdt"};
  const auto r4 = parse_command_line_args(extra_args);
  ASSERT_TRUE(r4.has_value());
  EXPECT_FALSE(r4.value().has_value());

  const std::array<std::string_view, 2> two_bare{"C:\\a.qdt", "C:\\b.qdt"};
  const auto r5 = parse_command_line_args(two_bare);
  ASSERT_TRUE(r5.has_value());
  EXPECT_FALSE(r5.value().has_value());
}

#ifdef _WIN32
TEST(HostCommandLineWin32, ParsesQuotedAndArabicPathsWithCommandLineToArgvW) {
  const std::wstring cmd =
      L"--open \"C:\\\u0645\u062C\u0644\u062F\\my doc.qdt\"";
  const auto res = qassimz::host_app::parse_command_line_win32(cmd.c_str());
  ASSERT_TRUE(res.has_value()) << res.error().to_string();
  ASSERT_TRUE(res.value().has_value());
  const std::filesystem::path expected(
      L"C:\\\u0645\u062C\u0644\u062F\\my doc.qdt");
  EXPECT_EQ(res.value().value_or(""), qcore::path_to_utf8(expected));

  const auto empty_res = qassimz::host_app::parse_command_line_win32(L"   \t ");
  ASSERT_TRUE(empty_res.has_value());
  EXPECT_FALSE(empty_res.value().has_value());
}

TEST(HostCommandLineWin32, OpensRegularFileReadOnlyAndRejectsDirectory) {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "qcore-cli-open-test";
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  ASSERT_TRUE(std::filesystem::create_directories(dir, ec));

  const std::filesystem::path doc = dir / "sample.qdt";
  {
    std::ofstream out(doc, std::ios::binary);
    ASSERT_TRUE(out.is_open());
    out << "qdt-probe";
  }

  const auto opened = qassimz::host_app::open_document_readonly_no_reparse(doc);
  ASSERT_TRUE(opened.has_value()) << opened.error().to_string();
  EXPECT_TRUE(static_cast<bool>(opened.value()));

  const auto dir_res =
      qassimz::host_app::open_document_readonly_no_reparse(dir);
  EXPECT_FALSE(dir_res.has_value());

  std::filesystem::remove_all(dir, ec);
}
#endif

}  // namespace
