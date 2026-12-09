#include "fonts_activation.hpp"

#include <cstdint>
#include <string>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/json/json.hpp"

namespace qassimz::fontdraft {
namespace {

namespace json = qcore::json;

json::value face_value(const qcore::fonts::font_entry& font,
                       const std::string& url) {
  json::value::object_type out;
  out.emplace_back("font_id", json::value::string(font.id));
  out.emplace_back("style", json::value::string(font.style));
  out.emplace_back("format", json::value::string(font.format));
  out.emplace_back("sha256", json::value::string(font.sha256));
  out.emplace_back("url", json::value::string(url));
  return json::value::object(std::move(out));
}

json::value skipped_value(const qcore::fonts::weight_slot& slot,
                          const std::string& reason) {
  json::value::object_type out;
  out.emplace_back("font_id", json::value::string(slot.font_id));
  out.emplace_back("weight",
                   json::value::integer(static_cast<std::int64_t>(slot.weight)));
  out.emplace_back("reason", json::value::string(reason));
  return json::value::object(std::move(out));
}

}  // namespace

qcore::result<std::string> faces_payload(
    const qcore::fonts::index_snapshot& snapshot, std::string_view family_id,
    std::string_view base_url, const served_paths& served) {
  const auto family = snapshot.families().find(std::string(family_id));
  if (family == snapshot.families().end()) {
    return qcore::result<std::string>::err(qcore::make_error(
        qcore::errors::kInvalidArgument, "fonts.activation",
        "unknown family: " + std::string(family_id)));
  }

  json::value::object_type faces;
  json::value::object_type skipped;
  std::int64_t face_index = 0;
  std::int64_t skipped_index = 0;
  for (const auto& slot : family->second.weights) {
    const auto font = snapshot.fonts().find(slot.font_id);
    if (font == snapshot.fonts().end()) {
      skipped.emplace_back(std::to_string(skipped_index++),
                           skipped_value(slot, "unknown_font"));
      continue;
    }
    if (font->second.deprecated) {
      skipped.emplace_back(std::to_string(skipped_index++),
                           skipped_value(slot, "deprecated"));
      continue;
    }
    const auto path = served.find(slot.font_id);
    if (path == served.end() || path->second.empty()) {
      skipped.emplace_back(std::to_string(skipped_index++),
                           skipped_value(slot, "not_served"));
      continue;
    }
    std::string url(base_url);
    if (!url.empty() && url.back() == '/') {
      url.pop_back();
    }
    url.push_back('/');
    url += path->second;
    json::value face = face_value(font->second, url);
    // The weight belongs to the family's slot, not to the font record.
    const auto* weight = face.find("weight");
    (void)weight;
    json::value::object_type with_weight;
    with_weight.emplace_back(
        "weight", json::value::integer(static_cast<std::int64_t>(slot.weight)));
    for (const auto& field : face.as_object()) {
      with_weight.emplace_back(field.first, field.second);
    }
    faces.emplace_back(std::to_string(face_index++),
                       json::value::object(std::move(with_weight)));
  }

  json::value::object_type out;
  out.emplace_back("family", json::value::string(family->second.id));
  out.emplace_back("name", json::value::string(family->second.name));
  out.emplace_back("name_ar", json::value::string(family->second.name_ar));
  out.emplace_back("face_count", json::value::integer(face_index));
  out.emplace_back("skipped_count", json::value::integer(skipped_index));
  out.emplace_back("faces", json::value::object(std::move(faces)));
  out.emplace_back("skipped", json::value::object(std::move(skipped)));
  return qcore::result<std::string>::ok(json::value::object(std::move(out)).to_string());
}

}  // namespace qassimz::fontdraft
