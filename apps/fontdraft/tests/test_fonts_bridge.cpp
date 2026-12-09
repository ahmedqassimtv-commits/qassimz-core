// FontDraft bridge payloads — the panel's data contract.
//
// Every payload is re-parsed with the strict qcore::json parser, which
// refuses JSON arrays: a passing test proves the payload the host sends is
// one the panel can actually receive. Lists travel as objects keyed "0",
// "1", ... with a count beside them (docs/ENGINE_API.md, bridge section).
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>

#include "fonts_bridge.hpp"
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

}  // namespace

TEST(FontsBridge, FirstPageParsesAndCarriesNumberedFamilies) {
  const auto snapshot = load();
  auto payload = qassimz::fontdraft::families_payload(snapshot, "", 1);
  ASSERT_TRUE(payload.has_value());
  const auto value = parse_strict(payload.value());

  EXPECT_EQ(field(value, "family_count").as_integer().value(), 1);
  const auto& families = field(value, "families").as_object();
  ASSERT_EQ(families.size(), 1u);
  ASSERT_EQ(families.front().first, std::string("0"));

  const auto& entry = families.front().second;
  EXPECT_FALSE(field(entry, "id").as_string().empty());
  EXPECT_FALSE(field(entry, "name").as_string().empty());
  EXPECT_NE(entry.find("name_ar"), nullptr);
  EXPECT_NE(entry.find("designer"), nullptr);
  EXPECT_NE(entry.find("languages"), nullptr);
  const auto& licence = field(entry, "licence");
  EXPECT_NE(licence.find("spdx"), nullptr);
  EXPECT_NE(licence.find("name"), nullptr);
  EXPECT_NE(licence.find("url"), nullptr);
  EXPECT_NE(licence.find("file"), nullptr);
  EXPECT_NE(licence.find("file_sha256"), nullptr);

  EXPECT_TRUE(field(value, "has_more").as_boolean());
  EXPECT_FALSE(field(value, "next_cursor").as_string().empty());
  EXPECT_EQ(field(value, "cursor").as_string(), std::string());
}

TEST(FontsBridge, CursorIsEchoedAndPagesDoNotRepeatFamilies) {
  const auto snapshot = load();
  auto first = qassimz::fontdraft::families_payload(snapshot, "", 1);
  ASSERT_TRUE(first.has_value());
  const auto first_value = parse_strict(first.value());
  const std::string cursor = field(first_value, "next_cursor").as_string();

  auto second = qassimz::fontdraft::families_payload(snapshot, cursor, 1);
  ASSERT_TRUE(second.has_value());
  const auto second_value = parse_strict(second.value());
  EXPECT_EQ(field(second_value, "cursor").as_string(), cursor);

  const auto& first_family = field(first_value, "families").as_object().front().second;
  const auto& second_family = field(second_value, "families").as_object().front().second;
  EXPECT_NE(field(first_family, "id").as_string(),
            field(second_family, "id").as_string());
}

TEST(FontsBridge, PagingThroughTheWholeLibraryEndsWithoutCursor) {
  const auto snapshot = load();
  std::size_t seen = 0;
  std::string cursor;
  bool ended = false;
  for (int guard = 0; guard < 64; ++guard) {
    auto payload = qassimz::fontdraft::families_payload(snapshot, cursor, 1);
    ASSERT_TRUE(payload.has_value());
    const auto value = parse_strict(payload.value());
    seen += static_cast<std::size_t>(field(value, "family_count").as_integer().value());
    if (!field(value, "has_more").as_boolean()) {
      EXPECT_TRUE(field(value, "next_cursor").as_string().empty());
      ended = true;
      break;
    }
    cursor = field(value, "next_cursor").as_string();
  }
  EXPECT_TRUE(ended);
  EXPECT_EQ(seen, snapshot.families().size());
  EXPECT_GT(seen, 0u);
}

TEST(FontsBridge, UnknownCursorIsRefused) {
  const auto snapshot = load();
  auto payload = qassimz::fontdraft::families_payload(snapshot, "no-such-family", 1);
  EXPECT_FALSE(payload.has_value());
}

TEST(FontsBridge, EveryAdvertisedWeightNamesAKnownFont) {
  const auto snapshot = load();
  auto payload = qassimz::fontdraft::families_payload(snapshot, "", 1000);
  ASSERT_TRUE(payload.has_value());
  const auto value = parse_strict(payload.value());
  const auto& families = field(value, "families").as_object();
  ASSERT_FALSE(families.empty());

  std::size_t checked = 0;
  for (const auto& [key, family] : families) {
    const auto& weights = field(family, "weights").as_object();
    EXPECT_EQ(static_cast<std::size_t>(field(family, "weight_count").as_integer().value()),
              weights.size());
    for (std::size_t i = 0; i < weights.size(); ++i) {
      EXPECT_EQ(weights[i].first, std::to_string(i));
      const auto& slot = weights[i].second;
      const std::string font_id = field(slot, "font_id").as_string();
      EXPECT_TRUE(snapshot.fonts().find(font_id) != snapshot.fonts().end());
      EXPECT_GT(field(slot, "weight").as_integer().value(), 0);
      EXPECT_EQ(field(slot, "usable").as_boolean(), snapshot.is_usable(font_id));
      ++checked;
    }
  }
  EXPECT_GT(checked, 0u);
}

TEST(FontsBridge, DeprecatedWeightIsShownMarkedAndRefused) {
  const auto snapshot = load();
  auto payload = qassimz::fontdraft::families_payload(snapshot, "", 1000);
  ASSERT_TRUE(payload.has_value());
  const auto value = parse_strict(payload.value());
  const auto& families = field(value, "families").as_object();

  std::size_t deprecated_seen = 0;
  for (const auto& [key, family] : families) {
    for (const auto& [slot_key, slot] : field(family, "weights").as_object()) {
      const std::string font_id = field(slot, "font_id").as_string();
      const auto font = snapshot.fonts().find(font_id);
      ASSERT_TRUE(font != snapshot.fonts().end());
      const bool expected_deprecated = font->second.deprecated;
      EXPECT_EQ(field(slot, "deprecated").as_boolean(), expected_deprecated);
      if (expected_deprecated) {
        ++deprecated_seen;
        // Shown in the list, refused by the panel.
        EXPECT_FALSE(field(slot, "usable").as_boolean());
      }
    }
  }
  // The fixture ships one deprecated font that a family still advertises.
  EXPECT_GT(deprecated_seen, 0u);
}

TEST(FontsBridge, StatusPayloadCountsMatchTheSnapshot) {
  const auto snapshot = load();
  auto payload = qassimz::fontdraft::status_payload(snapshot);
  ASSERT_TRUE(payload.has_value());
  const auto value = parse_strict(payload.value());

  EXPECT_EQ(static_cast<std::size_t>(field(value, "family_count").as_integer().value()),
            snapshot.families().size());
  EXPECT_EQ(static_cast<std::size_t>(field(value, "font_count").as_integer().value()),
            snapshot.fonts().size());
  EXPECT_EQ(static_cast<std::size_t>(field(value, "excluded_count").as_integer().value()),
            snapshot.excluded().size());

  const auto& excluded = field(value, "excluded").as_object();
  ASSERT_EQ(excluded.size(), snapshot.excluded().size());
  for (std::size_t i = 0; i < excluded.size(); ++i) {
    EXPECT_EQ(excluded[i].first, std::to_string(i));
    EXPECT_FALSE(field(excluded[i].second, "id").as_string().empty());
    EXPECT_FALSE(field(excluded[i].second, "reason").as_string().empty());
  }
  EXPECT_FALSE(field(value, "library").as_string().empty());
  EXPECT_FALSE(field(value, "library_version").as_string().empty());
}
