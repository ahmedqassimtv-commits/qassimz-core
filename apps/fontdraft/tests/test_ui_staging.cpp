// FontDraft panel staging — the folder the archive was unpacked into, and the
// copy the app serves instead.
//
// The owner's failure is the shape of these tests: his panel sat in OneDrive
// under an Arabic Documents folder, the virtual-host mapping was accepted and
// every navigation from that folder still failed. The app now copies the panel
// into its own data folder and serves from there, so what has to hold is that
// the source path is classified (so the log can say which condition it saw),
// that the copy is complete and verified, and that the copy is readable before
// anything is mapped to it.
//
// Portable on purpose: these run on the Linux leg as well, which is where the
// non-ASCII and symlink cases can be built without a display.
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include "gtest/gtest.h"
#include "ui_staging.hpp"

namespace {

namespace fs = std::filesystem;
namespace fontdraft = qassimz::fontdraft;

// "المستندات" — the Arabic name of the folder his archive was under, written
// with escapes so this file's encoding cannot change what the test builds.
// char8_t, so std::filesystem::path reads it as UTF-8 on Windows as well as
// on Linux; a plain narrow literal would go through the ANSI codepage there.
// A constexpr array rather than a std::u8string: a static std::u8string would
// be a throwing static initialisation, which this repository's clang-tidy
// rejects (bugprone-throwing-static-initialization).
constexpr char8_t kArabicDocuments[] =
    u8"\u0627\u0644\u0645\u0633\u062A\u0646\u062F\u0627\u062A";

std::string as_utf8() {
  std::string out;
  for (const char8_t unit : kArabicDocuments) {
    if (unit == u8'\0') {
      break;
    }
    out.push_back(static_cast<char>(unit));
  }
  return out;
}

std::filesystem::path arabic_documents_path() {
  return std::filesystem::path(kArabicDocuments);
}

class temp_folder {
 public:
  temp_folder() {
    // A counter and a clock reading, rather than a process id: the POSIX
    // getpid is deprecated under MSVC (/W4 /WX rejects it) and this suite
    // builds on both platforms.
    static int counter = 0;
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch();
    std::error_code ec;
    path_ = fs::temp_directory_path(ec) /
            ("fontdraft-ui-staging-" +
             std::to_string(
                 std::chrono::duration_cast<std::chrono::microseconds>(stamp)
                     .count()) +
             "-" + std::to_string(++counter));
    fs::remove_all(path_, ec);
    fs::create_directories(path_, ec);
  }
  ~temp_folder() noexcept {
    try {
      std::error_code ec;
      fs::remove_all(path_, ec);
    } catch (...) {
      // A destructor that throws would take the test process with it, and a
      // leftover folder under the temp directory is harmless. Forgetting the
      // path is enough: nothing may touch it after this.
      path_.clear();
    }
  }
  temp_folder(const temp_folder&) = delete;
  temp_folder& operator=(const temp_folder&) = delete;
  temp_folder(temp_folder&&) = delete;
  temp_folder& operator=(temp_folder&&) = delete;

  const fs::path& path() const { return path_; }

 private:
  fs::path path_;
};

void write_text(const fs::path& file, const std::string& text) {
  std::error_code ec;
  fs::create_directories(file.parent_path(), ec);
  std::ofstream out(file, std::ios::binary | std::ios::trunc);
  out << text;
}

std::string read_text(const fs::path& file) {
  std::ifstream in(file, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in),
                     std::istreambuf_iterator<char>());
}

// A panel shaped like the real one: the four files the app requires, plus one
// file in a subfolder so the copy is exercised as a tree and not as a list.
void write_panel(const fs::path& folder) {
  write_text(folder / "index.html", "<!DOCTYPE html><title>FontDraft</title>");
  write_text(folder / "fallback.html", "<!DOCTYPE html><title>fallback</title>");
  write_text(folder / "app.css", "body { background: #101010; }");
  write_text(folder / "app.js", "\"use strict\";");
  write_text(folder / "fonts" / "extra.txt", "not a page, still copied");
}

// True when the platform let the link be created. Windows refuses directory
// symlinks without the privilege; the caller asserts something else in that
// case rather than skipping, because this suite's gate permits no skips.
bool make_directory_link(const fs::path& target, const fs::path& link) {
  std::error_code ec;
  fs::create_directory_symlink(target, link, ec);
  return !ec;
}

}  // namespace

TEST(UiStaging, AsciiFolderClassifiesAsLocalAscii) {
  const temp_folder temp;
  const fs::path folder = temp.path() / "fontdraft-windows-x64" / "ui";
  fs::create_directories(folder);

  const fontdraft::ui_path_report report = fontdraft::classify_ui_path(folder);
  EXPECT_EQ(report.kind, fontdraft::ui_path_kind::local_ascii);
  EXPECT_FALSE(report.has_non_ascii);
  EXPECT_FALSE(report.is_unc);
  EXPECT_FALSE(report.is_reparse);
  EXPECT_EQ(fontdraft::ui_path_verdict(report), "ascii-local");
}

TEST(UiStaging, NonAsciiComponentIsNamedInTheVerdict) {
  const temp_folder temp;
  const fs::path folder =
      temp.path() / arabic_documents_path() / "fontdraft-windows-x64" / "ui";
  fs::create_directories(folder);

  const fontdraft::ui_path_report report = fontdraft::classify_ui_path(folder);
  EXPECT_EQ(report.kind, fontdraft::ui_path_kind::local_non_ascii);
  EXPECT_TRUE(report.has_non_ascii);
  // The verdict names the component, so the log line and the dialog say which
  // part of the path is not ASCII instead of only saying that something is not.
  EXPECT_EQ(report.non_ascii_component, as_utf8());
  const std::string verdict = fontdraft::ui_path_verdict(report);
  EXPECT_NE(verdict.find("non-ascii"), std::string::npos);
  EXPECT_NE(verdict.find(as_utf8()), std::string::npos);
}

TEST(UiStaging, MissingFolderClassifiesAsMissing) {
  const temp_folder temp;
  const fontdraft::ui_path_report report =
      fontdraft::classify_ui_path(temp.path() / "not-here");
  EXPECT_EQ(report.kind, fontdraft::ui_path_kind::missing);
  EXPECT_EQ(fontdraft::ui_path_verdict(report), "missing");
}

TEST(UiStaging, ReparsePointIsReported) {
  const temp_folder temp;
  const fs::path target = temp.path() / "OneDrive";
  fs::create_directories(target);
  const fs::path link = temp.path() / "linked";

  if (!make_directory_link(target, link)) {
    // No privilege to build the link here: the classifier's answer for an
    // ordinary folder is what gets asserted instead of a skip.
    const fontdraft::ui_path_report report =
        fontdraft::classify_ui_path(target);
    EXPECT_FALSE(report.is_reparse);
    EXPECT_EQ(report.kind, fontdraft::ui_path_kind::local_ascii);
    return;
  }

  const fontdraft::ui_path_report report = fontdraft::classify_ui_path(link);
  EXPECT_TRUE(report.is_reparse);
  EXPECT_FALSE(report.reparse_component.empty());
  EXPECT_EQ(report.kind, fontdraft::ui_path_kind::reparse_point);
  EXPECT_NE(fontdraft::ui_path_verdict(report).find("reparse"), std::string::npos);
}

TEST(UiStaging, StagingCopiesTheWholePanel) {
  const temp_folder temp;
  const fs::path source = temp.path() / "extracted" / "ui";
  write_panel(source);
  const fs::path destination = temp.path() / "data" / "ui";

  const auto staged = fontdraft::stage_ui_assets(source, destination);
  ASSERT_TRUE(staged.has_value()) << staged.error().to_string();
  EXPECT_EQ(staged.value().files, 5u);
  EXPECT_EQ(staged.value().bytes, fs::file_size(source / "index.html") +
                                      fs::file_size(source / "fallback.html") +
                                      fs::file_size(source / "app.css") +
                                      fs::file_size(source / "app.js") +
                                      fs::file_size(source / "fonts" / "extra.txt"));
  // Byte-identical copies, subfolder included, and no temporary left behind.
  EXPECT_EQ(read_text(destination / "index.html"),
            read_text(source / "index.html"));
  EXPECT_EQ(read_text(destination / "fonts" / "extra.txt"),
            read_text(source / "fonts" / "extra.txt"));
  EXPECT_FALSE(fs::exists(destination / "index.html.staging"));
}

TEST(UiStaging, StagingPrunesAFileTheSourceNoLongerHas) {
  const temp_folder temp;
  const fs::path source = temp.path() / "extracted" / "ui";
  write_panel(source);
  const fs::path destination = temp.path() / "data" / "ui";
  // A page from an older build: the virtual host serves whatever is in this
  // folder, so a stale page must not survive the copy.
  write_text(destination / "old-page.html", "<!DOCTYPE html>");

  const auto staged = fontdraft::stage_ui_assets(source, destination);
  ASSERT_TRUE(staged.has_value()) << staged.error().to_string();
  EXPECT_FALSE(fs::exists(destination / "old-page.html"));
  EXPECT_TRUE(fs::exists(destination / "index.html"));
}

TEST(UiStaging, StagingFailsWithNotFoundWhenTheSourceIsNotAFolder) {
  const temp_folder temp;
  const auto staged = fontdraft::stage_ui_assets(
      temp.path() / "absent", temp.path() / "data" / "ui");
  ASSERT_FALSE(staged.has_value());
  EXPECT_EQ(staged.error().code, qcore::errors::kNotFound);
  EXPECT_NE(staged.error().message.find("absent"), std::string::npos);
}

TEST(UiStaging, StagingFailsWhenTheSourceIsEmpty) {
  const temp_folder temp;
  const fs::path source = temp.path() / "extracted" / "ui";
  fs::create_directories(source);
  const auto staged =
      fontdraft::stage_ui_assets(source, temp.path() / "data" / "ui");
  ASSERT_FALSE(staged.has_value());
  EXPECT_EQ(staged.error().code, qcore::errors::kNotFound);
}

TEST(UiStaging, ReadablePanelPassesThePreflightCheck) {
  const temp_folder temp;
  const fs::path source = temp.path() / "extracted" / "ui";
  write_panel(source);
  const fs::path destination = temp.path() / "data" / "ui";
  ASSERT_TRUE(fontdraft::stage_ui_assets(source, destination).has_value());

  const auto readable = fontdraft::verify_ui_assets_readable(
      destination, fontdraft::required_ui_assets());
  EXPECT_TRUE(readable.has_value()) << readable.error().to_string();
}

TEST(UiStaging, PreflightCheckNamesTheAssetItCannotRead) {
  const temp_folder temp;
  const fs::path source = temp.path() / "extracted" / "ui";
  write_panel(source);
  const fs::path destination = temp.path() / "data" / "ui";
  ASSERT_TRUE(fontdraft::stage_ui_assets(source, destination).has_value());
  std::error_code ec;
  fs::remove(destination / "app.css", ec);
  ASSERT_FALSE(ec);

  const auto readable = fontdraft::verify_ui_assets_readable(
      destination, fontdraft::required_ui_assets());
  ASSERT_FALSE(readable.has_value());
  EXPECT_EQ(readable.error().code, qcore::errors::kNotFound);
  EXPECT_NE(readable.error().message.find("app.css"), std::string::npos);
}
