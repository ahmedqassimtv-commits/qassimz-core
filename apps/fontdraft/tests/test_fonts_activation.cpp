// FontDraft activation payloads (ORDER 66 Stage C): one family's faces as the
// panel's @font-face data. Every payload is re-parsed with the strict parser,
// which refuses JSON arrays, so a passing test proves the page can receive it.
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>

#include "fonts_activation.hpp"
#include "gtest/gtest.h"
#include "qcore/json/json.hpp"

namespace {

std::string read_fixture() {
  std::ifstream in(FONTDRAFT_FIXTURE_PATH, std::ios::binary);
  std::ostringstream text;
  text << in.rdbuf();
  return text.str();
}

qcore::fonts::index_snapshot load() {
  auto parsed = qcore::fonts::parse_index(read_fixture());
  EXPECT_TRUE(parsed.has_value());
  return std::move(parsed).take_value();
}

qcore::json::value parse_strict(const std::string& text) {
  auto parsed = qcore::json::parse(text);
  EXPECT_TRUE(parsed.has_value());
  return std::move(parsed).take_value();
}

const qcore::json::value& field(const qcore::json::value& object, const char* key) {
  const qcore::json::value* found = object.find(key);
  EXPECT_NE(found, nullptr);
  return *found;
}

qassimz::fontdraft::served_paths served_for(
    const qcore::fonts::index_snapshot& snapshot) {
  qassimz::fontdraft::served_paths served;
  for (const auto& entry : snapshot.fonts()) {
    served.emplace(entry.first, entry.second.file);
  }
  return served;
}

constexpr qassimz::fontdraft::asset_origin kOrigin{
    "https://fonts.qassimz.local"};
constexpr qassimz::fontdraft::asset_origin kOriginWithSlash{
    "https://fonts.qassimz.local/"};

}  // namespace

TEST(FontsActivation, ServesEveryUsableFaceUnderTheMappedHost) {
  const auto snapshot = load();
  auto payload = qassimz::fontdraft::faces_payload(
      snapshot, "alpha-sans", kOrigin, served_for(snapshot));
  ASSERT_TRUE(payload.has_value());
  const auto value = parse_strict(payload.value());

  EXPECT_EQ(field(value, "family").as_string(), std::string("alpha-sans"));
  const auto& faces = field(value, "faces").as_object();
  ASSERT_FALSE(faces.empty());
  EXPECT_EQ(static_cast<std::size_t>(field(value, "face_count").as_integer().value()),
            faces.size());
  for (std::size_t i = 0; i < faces.size(); ++i) {
    EXPECT_EQ(faces[i].first, std::to_string(i));
    const auto& face = faces[i].second;
    const std::string font_id = field(face, "font_id").as_string();
    const auto font = snapshot.fonts().find(font_id);
    ASSERT_TRUE(font != snapshot.fonts().end());
    EXPECT_FALSE(font->second.deprecated);
    EXPECT_EQ(field(face, "format").as_string(), font->second.format);
    EXPECT_EQ(field(face, "style").as_string(), font->second.style);
    EXPECT_GT(field(face, "weight").as_integer().value(), 0);
    EXPECT_EQ(field(face, "url").as_string(),
              std::string("https://fonts.qassimz.local/") + font->second.file);
  }
}

TEST(FontsActivation, DeprecatedFaceIsSkippedAndNeverServed) {
  const auto snapshot = load();
  auto payload = qassimz::fontdraft::faces_payload(
      snapshot, "beta-serif", kOrigin, served_for(snapshot));
  ASSERT_TRUE(payload.has_value());
  const auto value = parse_strict(payload.value());

  const auto& skipped = field(value, "skipped").as_object();
  ASSERT_FALSE(skipped.empty());
  bool saw_deprecated = false;
  for (const auto& entry : skipped) {
    if (field(entry.second, "reason").as_string() != "deprecated") {
      continue;
    }
    saw_deprecated = true;
    const std::string font_id = field(entry.second, "font_id").as_string();
    const auto font = snapshot.fonts().find(font_id);
    ASSERT_TRUE(font != snapshot.fonts().end());
    EXPECT_TRUE(font->second.deprecated);
    for (const auto& face : field(value, "faces").as_object()) {
      EXPECT_NE(field(face.second, "font_id").as_string(), font_id);
    }
  }
  EXPECT_TRUE(saw_deprecated);
}

TEST(FontsActivation, FaceWithoutServedPathIsSkippedAsNotServed) {
  const auto snapshot = load();
  qassimz::fontdraft::served_paths empty;
  auto payload = qassimz::fontdraft::faces_payload(
      snapshot, "alpha-sans", kOrigin, empty);
  ASSERT_TRUE(payload.has_value());
  const auto value = parse_strict(payload.value());

  EXPECT_EQ(field(value, "face_count").as_integer().value(), 0);
  const auto& skipped = field(value, "skipped").as_object();
  ASSERT_FALSE(skipped.empty());
  EXPECT_EQ(field(skipped.front().second, "reason").as_string(),
            std::string("not_served"));
}

TEST(FontsActivation, TrailingSlashOnTheBaseUrlDoesNotDoubleUp) {
  const auto snapshot = load();
  auto payload = qassimz::fontdraft::faces_payload(
      snapshot, "alpha-sans", kOriginWithSlash, served_for(snapshot));
  ASSERT_TRUE(payload.has_value());
  const auto value = parse_strict(payload.value());
  const auto& face = field(value, "faces").as_object().front().second;
  const std::string url = field(face, "url").as_string();
  EXPECT_EQ(url.find("//files"), std::string::npos);
  EXPECT_EQ(url.rfind("https://fonts.qassimz.local/files/", 0), 0u);
}

TEST(FontsActivation, UnknownFamilyIsRefused) {
  const auto snapshot = load();
  auto payload = qassimz::fontdraft::faces_payload(
      snapshot, "no-such-family", kOrigin, served_for(snapshot));
  EXPECT_FALSE(payload.has_value());
}
