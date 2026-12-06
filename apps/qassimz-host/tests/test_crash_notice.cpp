// Crash-notice state tests: portable, temp directories only —
// a dump directory and an application data root per case.
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

#include "crash_notice.hpp"

namespace {

using qassimz::host_app::acknowledge_crash_notice;
using qassimz::host_app::dump_prefix;
using qassimz::host_app::kDumpSuffix;
using qassimz::host_app::kMarkerFileName;
using qassimz::host_app::kPrimaryLanguageArabic;
using qassimz::host_app::kReportSuffix;
using qassimz::host_app::language_from_primary;
using qassimz::host_app::read_crash_notice;

class CrashNoticeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    root_ = std::filesystem::temp_directory_path() /
            ("qassimz-crash-notice-" +
             std::to_string(::testing::UnitTest::GetInstance()
                                ->current_test_info()
                                ->line()));
    dumps_ = root_ / "crashes";
    app_data_ = root_ / "app-data";
    std::filesystem::create_directories(app_data_);
  }
  void TearDown() override { std::filesystem::remove_all(root_); }

  void write_report(const std::string& stem) {
    std::filesystem::create_directories(dumps_);
    std::ofstream(dumps_ / (stem + std::string(kDumpSuffix)),
                  std::ios::binary)
        << "dump";
    std::ofstream(dumps_ / (stem + std::string(kReportSuffix)),
                  std::ios::binary)
        << "{}";
  }

  std::filesystem::path root_;
  std::filesystem::path dumps_;
  std::filesystem::path app_data_;
};

TEST_F(CrashNoticeTest, MissingDirectoryIsNotPresent) {
  const auto state = read_crash_notice(dumps_, app_data_, 0x09);
  ASSERT_TRUE(state.has_value()) << state.error().to_string();
  EXPECT_FALSE(state.value().present);
  EXPECT_EQ(state.value().unacknowledged, 0U);
}

TEST_F(CrashNoticeTest, EmptyDirectoryIsNotPresent) {
  std::filesystem::create_directories(dumps_);
  const auto state = read_crash_notice(dumps_, app_data_, 0x09);
  ASSERT_TRUE(state.has_value()) << state.error().to_string();
  EXPECT_FALSE(state.value().present);
  EXPECT_EQ(state.value().unacknowledged, 0U);
}

TEST_F(CrashNoticeTest, OneReportWithoutMarkerIsUnacknowledged) {
  write_report(dump_prefix() + "-20261206-010101-1234");
  const auto state = read_crash_notice(dumps_, app_data_, 0x09);
  ASSERT_TRUE(state.has_value()) << state.error().to_string();
  EXPECT_TRUE(state.value().present);
  EXPECT_EQ(state.value().unacknowledged, 1U);
}

TEST_F(CrashNoticeTest, TwoReportsCountTwice) {
  write_report(dump_prefix() + "-20261206-010101-1234");
  write_report(dump_prefix() + "-20261206-020202-5678");
  const auto state = read_crash_notice(dumps_, app_data_, 0x09);
  ASSERT_TRUE(state.has_value()) << state.error().to_string();
  EXPECT_TRUE(state.value().present);
  EXPECT_EQ(state.value().unacknowledged, 2U);
}

TEST_F(CrashNoticeTest, AcknowledgeClearsTheNotice) {
  write_report(dump_prefix() + "-20261206-010101-1234");
  ASSERT_TRUE(acknowledge_crash_notice(app_data_).has_value());
  EXPECT_TRUE(
      std::filesystem::exists(app_data_ / kMarkerFileName));
  EXPECT_FALSE(std::filesystem::exists(dumps_ / kMarkerFileName));
  const auto state = read_crash_notice(dumps_, app_data_, 0x09);
  ASSERT_TRUE(state.has_value()) << state.error().to_string();
  EXPECT_FALSE(state.value().present);
  EXPECT_EQ(state.value().unacknowledged, 0U);
}

TEST_F(CrashNoticeTest, ReportAfterAcknowledgeShowsAgain) {
  write_report(dump_prefix() + "-20261206-010101-1234");
  ASSERT_TRUE(acknowledge_crash_notice(app_data_).has_value());
  write_report(dump_prefix() + "-20261206-030303-9012");
  // Filesystem timestamps can share a tick; move the new report
  // explicitly past the marker so the comparison is exact.
  const auto marker_time =
      std::filesystem::last_write_time(app_data_ / kMarkerFileName);
  std::filesystem::last_write_time(
      dumps_ / (dump_prefix() + "-20261206-030303-9012" +
                std::string(kDumpSuffix)),
      marker_time + std::chrono::seconds(2));
  const auto state = read_crash_notice(dumps_, app_data_, 0x09);
  ASSERT_TRUE(state.has_value()) << state.error().to_string();
  EXPECT_TRUE(state.value().present);
  EXPECT_EQ(state.value().unacknowledged, 1U);
}

TEST_F(CrashNoticeTest, SiblingsAndUnrelatedFilesAreIgnored) {
  write_report(dump_prefix() + "-20261206-010101-1234");
  std::ofstream(dumps_ / "unrelated.txt", std::ios::binary) << "x";
  std::ofstream(dumps_ / "other-20261206.dmp", std::ios::binary) << "x";
  std::ofstream(dumps_ / kMarkerFileName, std::ios::binary) << "x";
  const auto state = read_crash_notice(dumps_, app_data_, 0x09);
  ASSERT_TRUE(state.has_value()) << state.error().to_string();
  EXPECT_TRUE(state.value().present);
  EXPECT_EQ(state.value().unacknowledged, 1U);
}

TEST_F(CrashNoticeTest, LanguageFromPrimary) {
  EXPECT_EQ(language_from_primary(kPrimaryLanguageArabic), "ar");
  EXPECT_EQ(language_from_primary(0x09), "en");
  EXPECT_EQ(language_from_primary(0x00), "en");
  const auto arabic =
      read_crash_notice(dumps_, app_data_, kPrimaryLanguageArabic);
  ASSERT_TRUE(arabic.has_value());
  EXPECT_EQ(arabic.value().language, "ar");
}

#if !defined(_WIN32)
TEST_F(CrashNoticeTest, TransientStatErrorOnOneEntryDoesNotAbortNotice) {
  write_report(dump_prefix() + "-20261206-010101-1234");
  // A self-referencing symlink inside the dump directory causes
  // entry.is_regular_file(ec) to fail with ELOOP. Ensure a bad entry
  // lands last in directory iteration order so the pre-fix shared-ec
  // leak cannot be accidentally cleared by a subsequent valid entry.
  for (int i = 0; i < 64; ++i) {
    const auto loop_link =
        dumps_ / (dump_prefix() + "-20261206-999999-" + std::to_string(i) +
                  std::string(kDumpSuffix));
    std::filesystem::create_symlink(loop_link, loop_link);
    std::filesystem::path last_path;
    for (const auto& entry : std::filesystem::directory_iterator(dumps_)) {
      last_path = entry.path();
    }
    if (std::filesystem::is_symlink(std::filesystem::symlink_status(last_path))) {
      break;
    }
  }
  const auto state = read_crash_notice(dumps_, app_data_, 0x09);
  ASSERT_TRUE(state.has_value()) << state.error().to_string();
  EXPECT_TRUE(state.value().present);
  EXPECT_EQ(state.value().unacknowledged, 1U);
}
#endif

}  // namespace
