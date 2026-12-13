#include "fonts_bridge.hpp"

#include <cstdint>
#include <string>
#include <utility>

#include "qcore/json/json.hpp"

namespace qassimz::fontdraft {
namespace {

namespace json = qcore::json;

json::value::object_type licence_object(const qcore::fonts::licence& lic) {
  json::value::object_type out;
  out.emplace_back("spdx", json::value::string(lic.spdx));
  out.emplace_back("name", json::value::string(lic.name));
  out.emplace_back("url", json::value::string(lic.url));
  out.emplace_back("file", json::value::string(lic.file));
  out.emplace_back("file_sha256", json::value::string(lic.file_sha256));
  return out;
}

json::value family_value(const qcore::fonts::index_snapshot& snapshot,
                         const qcore::fonts::family_entry& family) {
  // The count belongs INSIDE the list object, not beside it: ENGINE_API.md
  // ("Lists in a bridge payload") says a list is an object with contiguous
  // numeric keys plus a count field named for the collection, so a reader walks
  // `0..count-1` of the object it is holding. Emitted as a sibling, the count is
  // invisible to every reader written to that rule - which is how the panel
  // showed no families and no weights at all.
  json::value::object_type weights;
  weights.emplace_back(
      "weight_count",
      json::value::integer(static_cast<std::int64_t>(family.weights.size())));
  std::int64_t index = 0;
  for (const auto& slot : family.weights) {
    json::value::object_type entry;
    entry.emplace_back("weight",
                       json::value::integer(static_cast<std::int64_t>(slot.weight)));
    entry.emplace_back("font_id", json::value::string(slot.font_id));
    const auto font = snapshot.fonts().find(slot.font_id);
    const bool known = font != snapshot.fonts().end();
    entry.emplace_back("style",
                       json::value::string(known ? font->second.style : std::string()));
    entry.emplace_back("format",
                       json::value::string(known ? font->second.format : std::string()));
    entry.emplace_back("deprecated",
                       json::value::boolean(known && font->second.deprecated));
    entry.emplace_back("usable", json::value::boolean(snapshot.is_usable(slot.font_id)));
    weights.emplace_back(std::to_string(index), json::value::object(std::move(entry)));
    ++index;
  }

  json::value::object_type out;
  out.emplace_back("id", json::value::string(family.id));
  out.emplace_back("name", json::value::string(family.name));
  out.emplace_back("name_ar", json::value::string(family.name_ar));
  out.emplace_back("designer", json::value::string(family.designer));
  out.emplace_back("languages", json::value::string(family.languages));
  out.emplace_back("licence", json::value::object(licence_object(family.lic)));
  out.emplace_back("weights", json::value::object(std::move(weights)));
  return json::value::object(std::move(out));
}

}  // namespace

qcore::result<std::string> families_payload(
    const qcore::fonts::index_snapshot& snapshot, std::string_view cursor,
    std::size_t limit) {
  auto page = qcore::fonts::page_families(snapshot, cursor, limit);
  if (!page.has_value()) {
    return qcore::result<std::string>::err(page.error());
  }
  const qcore::fonts::family_page& value = page.value();

  // Count first, then the entries: same rule as the weights list below.
  json::value::object_type families;
  families.emplace_back(
      "family_count",
      json::value::integer(static_cast<std::int64_t>(value.families.size())));
  std::int64_t index = 0;
  for (const auto& family : value.families) {
    families.emplace_back(std::to_string(index), family_value(snapshot, family));
    ++index;
  }

  json::value::object_type out;
  out.emplace_back("library", json::value::string(snapshot.library()));
  out.emplace_back("library_version", json::value::string(snapshot.library_version()));
  out.emplace_back("cursor", json::value::string(std::string(cursor)));
  out.emplace_back("next_cursor", json::value::string(value.next_cursor));
  out.emplace_back("has_more", json::value::boolean(value.has_more));
  out.emplace_back("families", json::value::object(std::move(families)));
  return qcore::result<std::string>::ok(json::value::object(std::move(out)).to_string());
}

qcore::result<std::string> status_payload(
    const qcore::fonts::index_snapshot& snapshot) {
  json::value::object_type excluded;
  excluded.emplace_back(
      "excluded_count",
      json::value::integer(static_cast<std::int64_t>(snapshot.excluded().size())));
  std::int64_t index = 0;
  for (const auto& [id, entry] : snapshot.excluded()) {
    json::value::object_type item;
    item.emplace_back("id", json::value::string(entry.id));
    item.emplace_back("name", json::value::string(entry.name));
    item.emplace_back("reason", json::value::string(entry.reason));
    item.emplace_back("evidence", json::value::string(entry.evidence));
    excluded.emplace_back(std::to_string(index), json::value::object(std::move(item)));
    ++index;
  }

  json::value::object_type out;
  out.emplace_back("library", json::value::string(snapshot.library()));
  out.emplace_back("library_version", json::value::string(snapshot.library_version()));
  out.emplace_back("generated_at", json::value::string(snapshot.generated_at()));
  out.emplace_back("notice", json::value::string(snapshot.notice()));
  out.emplace_back("family_count",
                   json::value::integer(static_cast<std::int64_t>(snapshot.families().size())));
  out.emplace_back("font_count",
                   json::value::integer(static_cast<std::int64_t>(snapshot.fonts().size())));
  out.emplace_back("excluded", json::value::object(std::move(excluded)));
  return qcore::result<std::string>::ok(json::value::object(std::move(out)).to_string());
}

}  // namespace qassimz::fontdraft
