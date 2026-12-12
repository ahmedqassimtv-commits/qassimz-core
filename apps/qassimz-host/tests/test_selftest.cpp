// apps/qassimz-host — tests for the headless settings-save self-test (E0.9).
//
// The runner is portable on purpose: the same code the Windows binary runs for
// GAP-02 is exercised here against a temporary directory, so a change that
// breaks the save loop or the flag is caught on the Linux legs too.
#include "selftest.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

using qassimz::host_app::kSettingsSelftestDefaultSaves;
using qassimz::host_app::kSettingsSelftestMaxSaves;
using qassimz::host_app::parse_settings_selftest_flag;

std::vector<std::string_view> tokens(std::initializer_list<std::string_view> in) {
  return std::vector<std::string_view>(in);
}

TEST(HostSelftestFlag, AbsentByDefault) {
  const auto request = parse_settings_selftest_flag(tokens({"--open", "x"}));
  EXPECT_FALSE(request.present);
  EXPECT_EQ(request.saves, kSettingsSelftestDefaultSaves);
}

TEST(HostSelftestFlag, BareFlagUsesTheDefaultCount) {
  const auto request = parse_settings_selftest_flag(
      tokens({"--selftest-settings-saves"}));
  EXPECT_TRUE(request.present);
  EXPECT_EQ(request.saves, kSettingsSelftestDefaultSaves);
}

TEST(HostSelftestFlag, SeparateCountIsTaken) {
  const auto request = parse_settings_selftest_flag(
      tokens({"--selftest-settings-saves", "5"}));
  EXPECT_TRUE(request.present);
  EXPECT_EQ(request.saves, 5);
}

TEST(HostSelftestFlag, EqualsFormIsTaken) {
  const auto request =
      parse_settings_selftest_flag(tokens({"--selftest-settings-saves=7"}));
  EXPECT_TRUE(request.present);
  EXPECT_EQ(request.saves, 7);
}

TEST(HostSelftestFlag, BadCountFallsBackToTheDefault) {
  for (const std::string_view bad :
       {"0", "-3", "abc", "99999", "1.5", ""}) {
    const auto request = parse_settings_selftest_flag(
        tokens({"--selftest-settings-saves", bad}));
    EXPECT_TRUE(request.present) << bad;
    EXPECT_EQ(request.saves, kSettingsSelftestDefaultSaves) << bad;
  }
}

TEST(HostSelftestFlag, TheBoundIsInclusiveAndAboveItIsRefused) {
  const auto at_bound = parse_settings_selftest_flag(tokens(
      {"--selftest-settings-saves", std::to_string(kSettingsSelftestMaxSaves)}));
  EXPECT_EQ(at_bound.saves, kSettingsSelftestMaxSaves);
  const auto over = parse_settings_selftest_flag(tokens(
      {"--selftest-settings-saves",
       std::to_string(kSettingsSelftestMaxSaves + 1)}));
  EXPECT_EQ(over.saves, kSettingsSelftestDefaultSaves);
}

TEST(HostSelftestRun, SavesEveryRoundAndLeavesAReadableFile) {
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "qassimz-selftest-test";
  std::error_code ignored;
  std::filesystem::remove_all(dir, ignored);
  std::filesystem::create_directories(dir);
  const std::filesystem::path settings = dir / "settings.json";

  EXPECT_TRUE(qassimz::host_app::run_settings_save_selftest(settings, 3));
  EXPECT_TRUE(std::filesystem::exists(settings));
  std::ifstream in(settings);
  const std::string contents((std::istreambuf_iterator<char>(in)),
                             std::istreambuf_iterator<char>());
  EXPECT_NE(contents.find("schema_version"), std::string::npos) << contents;
  EXPECT_NE(contents.find("selftest.save_index"), std::string::npos) << contents;

  // The transcript is the evidence the manual check produces: a printed
  // result alone is lost when the exe is launched without a console.
  const std::filesystem::path log = dir / "settings-selftest.log";
  ASSERT_TRUE(std::filesystem::exists(log));
  std::ifstream log_in(log);
  const std::string transcript((std::istreambuf_iterator<char>(log_in)),
                               std::istreambuf_iterator<char>());
  EXPECT_NE(transcript.find("RESULT: PASS - 3/3 saves succeeded"),
            std::string::npos) << transcript;
  EXPECT_NE(transcript.find("save 3/3: PASS"), std::string::npos) << transcript;

  std::filesystem::remove_all(dir, ignored);
}

}  // namespace
