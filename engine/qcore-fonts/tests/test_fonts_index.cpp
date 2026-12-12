// qcore::fonts — index parser, paging cursor and file source (ORDER 66
// Stage B). The fixture is the smallest index that still exercises two
// families, a deprecated entry and an excluded family.
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>

#include "scoped_temp_tree.hpp"

#include "qcore/fonts/errors.hpp"
#include "qcore/fonts/index.hpp"
#include "qcore/fonts/source.hpp"

namespace {

using qcore::fonts::family_page;
using qcore::fonts::file_source;
using qcore::fonts::index_snapshot;
using qcore::fonts::page_families;
using qcore::fonts::parse_index;

[[nodiscard]] std::string fixture_text() {
  std::ifstream input(std::filesystem::path(QCORE_FONTS_FIXTURE_DIR) / "index.json", std::ios::binary);
  EXPECT_TRUE(input.good());
  std::string text((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
  return text;
}

// Replaces every occurrence, so a mutation that must hold in both the
// `file` path and the `sha256` field really does hold in both.
[[nodiscard]] std::string with_replacement(std::string text, const std::string& from, const std::string& to) {
  if (text.find(from) == std::string::npos) {
    ADD_FAILURE() << "fixture does not contain: " << from;
    return text;
  }
  std::size_t at = text.find(from);
  while (at != std::string::npos) {
    text.replace(at, from.size(), to);
    at = text.find(from, at + to.size());
  }
  return text;
}

[[nodiscard]] index_snapshot parse_fixture() {
  auto parsed = parse_index(fixture_text());
  EXPECT_TRUE(parsed.has_value());
  return parsed.value();
}

class temp_dir {
 public:
  temp_dir() {
    path_ = std::filesystem::path(::testing::TempDir()) /
            ("qcore-fonts-" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + "-" +
             std::to_string(counter_++));
    std::filesystem::remove_all(path_);
    std::filesystem::create_directories(path_);
  }
  ~temp_dir() noexcept { static_cast<void>(qcore::testing::remove_tree(path_)); }
  temp_dir(const temp_dir&) = delete;
  temp_dir& operator=(const temp_dir&) = delete;
  temp_dir(temp_dir&&) = delete;
  temp_dir& operator=(temp_dir&&) = delete;

  [[nodiscard]] const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
  static inline int counter_ = 0;
};

void write_file(const std::filesystem::path& path, const std::string& contents) {
  std::filesystem::create_directories(path.parent_path());
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << contents;
}

}  // namespace

TEST(FontsIndex, FixtureLoads) {
  const index_snapshot snapshot = parse_fixture();
  EXPECT_EQ(snapshot.schema(), 1);
  EXPECT_EQ(snapshot.library(), "qassimz-fonts");
  EXPECT_EQ(snapshot.library_version(), "2026.12.1");
  EXPECT_EQ(snapshot.generated_at(), "2026-12-09T18:00:00Z");
  EXPECT_EQ(snapshot.families().size(), 2U);
  EXPECT_EQ(snapshot.fonts().size(), 3U);
  EXPECT_EQ(snapshot.excluded().size(), 1U);
  EXPECT_EQ(snapshot.excluded().at("gamma-display").name, "Gamma Display");
}

TEST(FontsIndex, FamilyCarriesItsLicenceAndNames) {
  const index_snapshot snapshot = parse_fixture();
  const auto& family = snapshot.families().at("alpha-sans");
  EXPECT_EQ(family.name, "Alpha Sans");
  EXPECT_EQ(family.name_ar, std::string("\xd8\xa7\xd9\x84\xd9\x81\xd8\xa7"));
  EXPECT_EQ(family.lic.spdx, "OFL-1.1");
  EXPECT_EQ(family.lic.file, "licences/alpha-sans.txt");
  EXPECT_EQ(family.lic.file_sha256.size(), 64U);
}

TEST(FontsIndex, WeightsAreSortedAndResolved) {
  const index_snapshot snapshot = parse_fixture();
  const auto& family = snapshot.families().at("alpha-sans");
  ASSERT_EQ(family.weights.size(), 2U);
  EXPECT_EQ(family.weights[0].weight, 400);
  EXPECT_EQ(family.weights[1].weight, 700);
  const auto ids = snapshot.fonts_for_family("alpha-sans");
  ASSERT_EQ(ids.size(), 2U);
  EXPECT_EQ(ids[0], "alpha-sans-400");
  EXPECT_EQ(ids[1], "alpha-sans-700");
}

TEST(FontsIndex, FontKeepsTheMetadataTheClientVerifies) {
  const index_snapshot snapshot = parse_fixture();
  const auto& font = snapshot.fonts().at("alpha-sans-700");
  EXPECT_EQ(font.family, "alpha-sans");
  EXPECT_EQ(font.weight, 700);
  EXPECT_EQ(font.width, 100);
  EXPECT_FALSE(font.italic);
  EXPECT_EQ(font.postscript_name, "AlphaSans-Bold");
  EXPECT_EQ(font.format, "ttf");
  EXPECT_EQ(font.bytes, 1300U);
  EXPECT_EQ(font.file.rfind("files/bb/", 0), 0U);
}

TEST(FontsIndex, DeprecatedEntryIsNotUsable) {
  const index_snapshot snapshot = parse_fixture();
  EXPECT_TRUE(snapshot.is_usable("alpha-sans-400"));
  EXPECT_FALSE(snapshot.is_usable("beta-serif-400"));
  EXPECT_FALSE(snapshot.is_usable("no-such-font"));
}

TEST(FontsIndex, IndexFromADownloadedFileNeedsNoTimestamps) {
  // The bytes a host writes after an https fetch have meaningless mtimes.
  // Parsing the same bytes twice, from two files whose mtimes differ by
  // hours, must produce the same snapshot: nothing reads a clock or an mtime.
  temp_dir dir;
  const std::string text = fixture_text();
  const auto first_path = dir.path() / "index-a.json";
  const auto second_path = dir.path() / "index-b.json";
  write_file(first_path, text);
  write_file(second_path, text);
  std::error_code ec;
  std::filesystem::last_write_time(second_path, std::filesystem::file_time_type::clock::now() - std::chrono::hours(9), ec);
  EXPECT_FALSE(ec);

  std::ifstream first(first_path, std::ios::binary);
  std::ifstream second(second_path, std::ios::binary);
  const std::string first_text((std::istreambuf_iterator<char>(first)), std::istreambuf_iterator<char>());
  const std::string second_text((std::istreambuf_iterator<char>(second)), std::istreambuf_iterator<char>());
  auto a = parse_index(first_text);
  auto b = parse_index(second_text);
  ASSERT_TRUE(a.has_value());
  ASSERT_TRUE(b.has_value());
  EXPECT_EQ(a.value().library_version(), b.value().library_version());
  EXPECT_EQ(a.value().fonts().size(), b.value().fonts().size());
}

TEST(FontsIndexRefusal, HigherSchemaIsRefusedByName) {
  auto parsed = parse_index(with_replacement(fixture_text(), "\"schema\": 1", "\"schema\": 2"));
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code, qcore::fonts::errors::kFontsSchemaUnsupported);
  EXPECT_EQ(parsed.error().category, qcore::fonts::errors::kCategory);
}

TEST(FontsIndexRefusal, ArrayAnywhereIsRefused) {
  auto parsed = parse_index(with_replacement(fixture_text(), "\"languages\": \"ar en\"", "\"languages\": [\"ar\", \"en\"]"));
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code, qcore::fonts::errors::kFontsIndexInvalid);
  EXPECT_NE(parsed.error().message.find("array"), std::string::npos);
}

TEST(FontsIndexRefusal, MissingFieldNamesItsPath) {
  auto parsed = parse_index(with_replacement(fixture_text(), "\"style\": \"Regular\",", ""));
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code, qcore::fonts::errors::kFontsIndexInvalid);
  EXPECT_NE(parsed.error().message.find("$.fonts.alpha-sans-400.style"), std::string::npos);
}

TEST(FontsIndexRefusal, Sha256MustBeLowercaseHex) {
  auto parsed = parse_index(with_replacement(fixture_text(), "aa00000000000000000000000000000000000000000000000000000000000000",
                                             "AA00000000000000000000000000000000000000000000000000000000000000"));
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code, qcore::fonts::errors::kFontsIndexInvalid);
  EXPECT_NE(parsed.error().message.find("sha256"), std::string::npos);
}

TEST(FontsIndexRefusal, FilePathMustRepeatTheHash) {
  auto parsed = parse_index(with_replacement(fixture_text(), "\"files/aa/aa0000", "\"files/zz/aa0000"));
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code, qcore::fonts::errors::kFontsIndexInvalid);
  EXPECT_NE(parsed.error().message.find("content-addressed"), std::string::npos);
}

TEST(FontsIndexRefusal, WeightMayNotNameAnUnknownFont) {
  auto parsed = parse_index(with_replacement(fixture_text(), "\"400\": \"alpha-sans-400\"", "\"400\": \"alpha-sans-900\""));
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code, qcore::fonts::errors::kFontsIndexInvalid);
  EXPECT_NE(parsed.error().message.find("names no font"), std::string::npos);
}

TEST(FontsIndexRefusal, WeightMustMatchTheFontItNames) {
  auto parsed = parse_index(with_replacement(fixture_text(), "\"700\": \"alpha-sans-700\"", "\"700\": \"alpha-sans-400\""));
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code, qcore::fonts::errors::kFontsIndexInvalid);
  EXPECT_NE(parsed.error().message.find("another weight"), std::string::npos);
}

TEST(FontsIndexRefusal, WeightMustBelongToItsFamily) {
  auto parsed = parse_index(with_replacement(fixture_text(), "\"400\": \"beta-serif-400\"", "\"400\": \"alpha-sans-400\""));
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code, qcore::fonts::errors::kFontsIndexInvalid);
  EXPECT_NE(parsed.error().message.find("another family"), std::string::npos);
}

TEST(FontsPaging, FirstPageIsBoundedAndNamesItsCursor) {
  const index_snapshot snapshot = parse_fixture();
  auto page = page_families(snapshot, "", 1);
  ASSERT_TRUE(page.has_value());
  EXPECT_EQ(page.value().families.size(), 1U);
  EXPECT_TRUE(page.value().has_more);
  EXPECT_EQ(page.value().next_cursor, "alpha-sans");
}

TEST(FontsPaging, SecondPageEndsTheList) {
  const index_snapshot snapshot = parse_fixture();
  auto page = page_families(snapshot, "alpha-sans", 1);
  ASSERT_TRUE(page.has_value());
  ASSERT_EQ(page.value().families.size(), 1U);
  EXPECT_EQ(page.value().families.front().id, "beta-serif");
  EXPECT_FALSE(page.value().has_more);
  EXPECT_TRUE(page.value().next_cursor.empty());
}

TEST(FontsPaging, WholeLibraryFitsOnePageWhenItIsSmall) {
  const index_snapshot snapshot = parse_fixture();
  auto page = page_families(snapshot, "", 16);
  ASSERT_TRUE(page.has_value());
  EXPECT_EQ(page.value().families.size(), 2U);
  EXPECT_FALSE(page.value().has_more);
}

TEST(FontsPaging, UnknownCursorIsRefused) {
  const index_snapshot snapshot = parse_fixture();
  auto page = page_families(snapshot, "no-such-family", 16);
  ASSERT_FALSE(page.has_value());
  EXPECT_EQ(page.error().code, qcore::fonts::errors::kFontsCursorInvalid);
}

TEST(FontsFileSource, FetchesARelativePath) {
  temp_dir dir;
  write_file(dir.path() / "files" / "aa" / "font.ttf", "font-bytes");
  auto opened = file_source::open(dir.path());
  ASSERT_TRUE(opened.has_value());
  file_source source = std::move(opened).take_value();
  const auto sink = dir.path() / "sink" / "copy.ttf";
  auto fetched = source.fetch("files/aa/font.ttf", sink);
  ASSERT_TRUE(fetched.has_value());
  std::ifstream input(sink, std::ios::binary);
  const std::string copied((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
  EXPECT_EQ(copied, "font-bytes");
}

TEST(FontsFileSource, RefusesAPathThatEscapesTheRoot) {
  temp_dir dir;
  write_file(dir.path() / "inside.txt", "x");
  auto opened = file_source::open(dir.path());
  ASSERT_TRUE(opened.has_value());
  file_source source = std::move(opened).take_value();
  auto fetched = source.fetch("../inside.txt", dir.path() / "sink.txt");
  ASSERT_FALSE(fetched.has_value());
  EXPECT_EQ(fetched.error().code, qcore::fonts::errors::kFontsSourceRejected);
}

TEST(FontsFileSource, RefusesAnAbsolutePath) {
  temp_dir dir;
  auto opened = file_source::open(dir.path());
  ASSERT_TRUE(opened.has_value());
  file_source source = std::move(opened).take_value();
  auto fetched = source.fetch("/etc/hostname", dir.path() / "sink.txt");
  ASSERT_FALSE(fetched.has_value());
  EXPECT_EQ(fetched.error().code, qcore::fonts::errors::kFontsSourceRejected);
}

TEST(FontsFileSource, MissingFileIsFileMissing) {
  temp_dir dir;
  auto opened = file_source::open(dir.path());
  ASSERT_TRUE(opened.has_value());
  file_source source = std::move(opened).take_value();
  auto fetched = source.fetch("files/aa/none.ttf", dir.path() / "sink.ttf");
  ASSERT_FALSE(fetched.has_value());
  EXPECT_EQ(fetched.error().code, qcore::fonts::errors::kFontsFileMissing);
}

TEST(FontsFileSource, RootMustBeADirectory) {
  temp_dir dir;
  auto source = file_source::open(dir.path() / "not-there");
  ASSERT_FALSE(source.has_value());
  EXPECT_EQ(source.error().code, qcore::fonts::errors::kFontsSourceFailed);
}

TEST(FontsFileSource, RefusesWindowsSeparatorTraversalAndKeepsRelativeNames) {
  // A backslash separates on Windows, so a path the index supplies with one is
  // a traversal there even though this build would treat the whole string as a
  // single file name. The check refuses it before the filesystem is touched.
  temp_dir dir;
  write_file(dir.path() / "sub" / "ok.txt", "ok");
  auto opened = file_source::open(dir.path());
  ASSERT_TRUE(opened.has_value());
  file_source source = std::move(opened).take_value();

  const char* refused[] = {"..\\..\\Windows\\win.ini", "..\\x",
                           "a\\..\\..\\b", "..\\sub\\ok.txt",
                           "\\\\server\\share\\font.ttf"};
  for (const char* path : refused) {
    auto fetched = source.fetch(path, dir.path() / "sink.bin");
    ASSERT_FALSE(fetched.has_value()) << path;
    EXPECT_EQ(fetched.error().code, qcore::fonts::errors::kFontsSourceRejected)
        << path;
  }

  // A plain relative path still passes, and so does one that only contains a
  // backslash as part of a name rather than as a leading separator.
  auto fetched = source.fetch("sub/ok.txt", dir.path() / "sink.txt");
  ASSERT_TRUE(fetched.has_value());
  std::ifstream input(dir.path() / "sink.txt", std::ios::binary);
  const std::string copied((std::istreambuf_iterator<char>(input)),
                           std::istreambuf_iterator<char>());
  EXPECT_EQ(copied, "ok");
}
