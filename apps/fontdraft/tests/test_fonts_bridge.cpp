// FontDraft bridge payloads — the panel's data contract.
//
// Every payload is re-parsed with the strict qcore::json parser, which
// refuses JSON arrays: a passing test proves the payload the host sends is
// one the panel can actually receive. A list travels as one object keyed "0",
// "1", ... with the count inside that same object (docs/ENGINE_API.md, bridge
// section), which is what a reader walks: 0..count-1 of the object it holds.
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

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

// A list object holds its count key beside its entries, so a loop over the
// object has to skip it: the count is a number, not an item.
bool is_index_key(const std::string& key) {
  return !key.empty() &&
         std::all_of(key.begin(), key.end(),
                     [](unsigned char c) { return std::isdigit(c) != 0; });
}

const qcore::json::value& first_item(const qcore::json::value& list) {
  for (const auto& [key, entry] : list.as_object()) {
    if (is_index_key(key)) {
      return entry;
    }
  }
  static const qcore::json::value empty{};
  ADD_FAILURE() << "list carries no items";
  return empty;
}

}  // namespace

TEST(FontsBridge, FirstPageParsesAndCarriesNumberedFamilies) {
  const auto snapshot = load();
  auto payload = qassimz::fontdraft::families_payload(snapshot, "", 1);
  ASSERT_TRUE(payload.has_value());
  const auto value = parse_strict(payload.value());

  const auto& families = field(value, "families").as_object();
  // The count is a member of the list object, not a sibling of it, and it comes
  // first so a reader that walks the object sees the length before the entries.
  EXPECT_EQ(field(value, "families").as_object().front().first,
            std::string("family_count"));
  ASSERT_EQ(families.size(), 2u);
  ASSERT_EQ(families.front().first, std::string("family_count"));
  ASSERT_EQ(families[1].first, std::string("0"));

  const auto& entry = families[1].second;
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

  const auto& first_family = first_item(field(first_value, "families"));
  const auto& second_family = first_item(field(second_value, "families"));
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
    seen += static_cast<std::size_t>(
        field(field(value, "families"), "family_count").as_integer().value());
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

// The panel's own reader, reproduced here: listOf(object, countKey) reads the
// count from the object it is handed and walks "0".."count-1" of that same
// object. Emitting the count as a SIBLING of the list made this return nothing,
// so the panel rendered no families at all - and no test caught it, because
// every other test read the payload the way the payload was written. This one
// reads it the way the panel does.
TEST(FontsBridge, ThePanelReaderFindsFamiliesAndTheirWeights) {
  const auto snapshot = load();
  auto payload = qassimz::fontdraft::families_payload(snapshot, "", 32);
  ASSERT_TRUE(payload.has_value());
  const auto value = parse_strict(payload.value());

  const auto list_of = [](const qcore::json::value& object,
                          const char* count_key) {
    std::vector<const qcore::json::value*> items;
    const qcore::json::value* count_value = object.find(count_key);
    if (count_value == nullptr || !count_value->as_integer().has_value()) {
      return items;
    }
    const std::int64_t count = count_value->as_integer().value();
    for (std::int64_t i = 0; i < count; ++i) {
      const qcore::json::value* item = object.find(std::to_string(i).c_str());
      if (item != nullptr) {
        items.push_back(item);
      }
    }
    return items;
  };

  const auto families = list_of(field(value, "families"), "family_count");
  ASSERT_FALSE(families.empty());
  EXPECT_EQ(families.size(), snapshot.families().size());

  for (const qcore::json::value* family : families) {
    EXPECT_FALSE(field(*family, "id").as_string().empty());
    EXPECT_FALSE(field(*family, "name").as_string().empty());
    const auto weights = list_of(field(*family, "weights"), "weight_count");
    EXPECT_FALSE(weights.empty()) << field(*family, "id").as_string();
    for (const qcore::json::value* slot : weights) {
      EXPECT_FALSE(field(*slot, "font_id").as_string().empty());
    }
  }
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
    if (!is_index_key(key)) {
      continue;
    }
    const auto& weights = field(family, "weights").as_object();
    EXPECT_EQ(weights.front().first, std::string("weight_count"));
    EXPECT_EQ(static_cast<std::size_t>(field(family, "weights").as_object().front().second
                                           .as_integer()
                                           .value()),
              weights.size() - 1);
    for (std::size_t i = 0; i + 1 < weights.size(); ++i) {
      EXPECT_EQ(weights[i + 1].first, std::to_string(i));
      const auto& slot = weights[i + 1].second;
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
    if (!is_index_key(key)) {
      continue;
    }
    for (const auto& [slot_key, slot] : field(family, "weights").as_object()) {
      if (!is_index_key(slot_key)) {
        continue;
      }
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
  const auto& excluded = field(value, "excluded").as_object();
  ASSERT_EQ(excluded.size(), snapshot.excluded().size() + 1);
  EXPECT_EQ(excluded.front().first, std::string("excluded_count"));
  EXPECT_EQ(static_cast<std::size_t>(excluded.front().second.as_integer().value()),
            snapshot.excluded().size());
  for (std::size_t i = 1; i < excluded.size(); ++i) {
    EXPECT_EQ(excluded[i].first, std::to_string(i - 1));
    EXPECT_FALSE(field(excluded[i].second, "id").as_string().empty());
    EXPECT_FALSE(field(excluded[i].second, "reason").as_string().empty());
  }
  EXPECT_FALSE(field(value, "library").as_string().empty());
  EXPECT_FALSE(field(value, "library_version").as_string().empty());
}
