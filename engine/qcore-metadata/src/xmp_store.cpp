#include "qcore/metadata/xmp_store.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/json/json.hpp"

namespace qcore::metadata {
namespace {

qcore::error make_meta_error(int code, std::string message) {
  return qcore::error{code, std::move(message), "metadata"};
}

bool is_ident_char(char ch) noexcept {
  const bool lower = (ch >= 'a' && ch <= 'z');
  const bool upper = (ch >= 'A' && ch <= 'Z');
  const bool digit = (ch >= '0' && ch <= '9');
  return lower || upper || digit || ch == '_' || ch == '-';
}

}  // namespace

bool is_valid_xmp_key(std::string_view key) noexcept {
  const std::size_t colon = key.find(':');
  if (colon == std::string_view::npos || colon == 0U ||
      colon + 1U >= key.size()) {
    return false;
  }
  const std::string_view prefix = key.substr(0U, colon);
  const std::string_view name = key.substr(colon + 1U);
  if (name.find(':') != std::string_view::npos) {
    return false;
  }
  for (const char ch : prefix) {
    if (!is_ident_char(ch)) {
      return false;
    }
  }
  for (const char ch : name) {
    if (!is_ident_char(ch)) {
      return false;
    }
  }
  return true;
}

std::string_view to_string(color_label label) noexcept {
  switch (label) {
    case color_label::none:
      return "none";
    case color_label::red:
      return "red";
    case color_label::yellow:
      return "yellow";
    case color_label::green:
      return "green";
    case color_label::blue:
      return "blue";
    case color_label::purple:
      return "purple";
  }
  return "none";
}

qcore::result<color_label> parse_color_label(std::string_view text) {
  if (text == "none") {
    return qcore::result<color_label>::ok(color_label::none);
  }
  if (text == "red") {
    return qcore::result<color_label>::ok(color_label::red);
  }
  if (text == "yellow") {
    return qcore::result<color_label>::ok(color_label::yellow);
  }
  if (text == "green") {
    return qcore::result<color_label>::ok(color_label::green);
  }
  if (text == "blue") {
    return qcore::result<color_label>::ok(color_label::blue);
  }
  if (text == "purple") {
    return qcore::result<color_label>::ok(color_label::purple);
  }
  return qcore::result<color_label>::err(make_meta_error(
      errors::kMetadataInvalidLabel,
      "unknown XMP color label: " + std::string(text)));
}

qcore::result<void> xmp_packet::set_rating(std::uint8_t stars) {
  if (stars > kMaxRating) {
    return qcore::result<void>::err(make_meta_error(
        errors::kMetadataInvalidRating, "rating must be between 0 and 5"));
  }
  rating_ = stars;
  return qcore::result<void>::ok();
}

qcore::result<void> xmp_packet::add_keyword(std::string keyword) {
  if (keyword.empty()) {
    return qcore::result<void>::err(make_meta_error(
        errors::kMetadataInvalidKey, "keyword must not be empty"));
  }
  if (std::find(keywords_.begin(), keywords_.end(), keyword) ==
      keywords_.end()) {
    keywords_.push_back(std::move(keyword));
  }
  return qcore::result<void>::ok();
}

bool xmp_packet::remove_keyword(std::string_view keyword) {
  const auto it = std::find(keywords_.begin(), keywords_.end(), keyword);
  if (it == keywords_.end()) {
    return false;
  }
  keywords_.erase(it);
  return true;
}

qcore::result<void> xmp_packet::set_property(std::string key,
                                             std::string value) {
  if (!is_valid_xmp_key(key)) {
    return qcore::result<void>::err(make_meta_error(
        errors::kMetadataInvalidKey,
        "XMP property key must be prefix:name: " + key));
  }
  for (auto& [k, v] : properties_) {
    if (k == key) {
      v = std::move(value);
      return qcore::result<void>::ok();
    }
  }
  properties_.emplace_back(std::move(key), std::move(value));
  return qcore::result<void>::ok();
}

std::optional<std::string> xmp_packet::get_property(
    std::string_view key) const {
 for (const auto& [k, v] : properties_) {
   if (k == key) {
     return v;
     
   }
 }
  return std::nullopt;
}

bool xmp_packet::remove_property(std::string_view key) {
 for (auto it = properties_.begin(); it != properties_.end(); ++it) {
   if (it->first == key) {
     properties_.erase(it);
     return true;
     
   }
 }
  return false;
}

std::string xmp_packet::to_json() const {
  qcore::json::value::array_type kw_arr;
  kw_arr.reserve(keywords_.size());
  for (const std::string& kw : keywords_) {
    kw_arr.push_back(qcore::json::value::string(kw));
  }

  qcore::json::value::object_type props_obj;
  props_obj.reserve(properties_.size());
  for (const auto& [k, v] : properties_) {
    props_obj.emplace_back(k, qcore::json::value::string(v));
  }

  qcore::json::value::object_type root;
  root.emplace_back(
      "rating", qcore::json::value::unsigned_integer(rating_));
  root.emplace_back(
      "label", qcore::json::value::string(std::string(to_string(label_))));
  root.emplace_back("keywords", qcore::json::value::array(std::move(kw_arr)));
  root.emplace_back("properties",
                    qcore::json::value::object(std::move(props_obj)));
  return qcore::json::value::object(std::move(root)).to_string();
}

qcore::result<xmp_packet> xmp_packet::from_json(const std::string& json_text) {
  auto parsed =
      qcore::json::parse(json_text, qcore::json::parse_options{true});
  if (!parsed.has_value()) {
    return qcore::result<xmp_packet>::err(make_meta_error(
        errors::kMetadataInvalidJson, parsed.error().message));
  }
  const qcore::json::value& root = parsed.value();
  if (!root.is_object()) {
    return qcore::result<xmp_packet>::err(make_meta_error(
        errors::kMetadataInvalidJson, "XMP JSON root must be an object"));
  }

  xmp_packet pkt;

  if (const qcore::json::value* r = root.find("rating"); r != nullptr) {
    if (!r->is_number()) {
      return qcore::result<xmp_packet>::err(make_meta_error(
          errors::kMetadataInvalidRating, "rating must be an integer"));
    }
    auto r_val = r->as_integer();
    if (!r_val.has_value() || r_val.value() < 0 ||
        r_val.value() > static_cast<std::int64_t>(kMaxRating)) {
      return qcore::result<xmp_packet>::err(make_meta_error(
          errors::kMetadataInvalidRating, "rating out of 0..5 range"));
    }
    auto set_r = pkt.set_rating(static_cast<std::uint8_t>(r_val.value()));
    if (!set_r.has_value()) {
      return qcore::result<xmp_packet>::err(set_r.error());
    }
  }

  if (const qcore::json::value* lbl = root.find("label"); lbl != nullptr) {
    if (!lbl->is_string()) {
      return qcore::result<xmp_packet>::err(make_meta_error(
          errors::kMetadataInvalidLabel, "label must be a string"));
    }
    auto parsed_lbl = parse_color_label(lbl->as_string());
    if (!parsed_lbl.has_value()) {
      return qcore::result<xmp_packet>::err(parsed_lbl.error());
    }
    pkt.set_label(parsed_lbl.value());
  }

  if (const qcore::json::value* kws = root.find("keywords"); kws != nullptr) {
    if (!kws->is_array()) {
      return qcore::result<xmp_packet>::err(make_meta_error(
          errors::kMetadataInvalidJson, "keywords must be an array"));
    }
    for (const qcore::json::value& item : kws->as_array()) {
      if (!item.is_string()) {
        return qcore::result<xmp_packet>::err(make_meta_error(
            errors::kMetadataInvalidJson, "keyword entries must be strings"));
      }
      auto add_res = pkt.add_keyword(item.as_string());
      if (!add_res.has_value()) {
        return qcore::result<xmp_packet>::err(add_res.error());
      }
    }
  }

  if (const qcore::json::value* props = root.find("properties");
      props != nullptr) {
    if (!props->is_object()) {
      return qcore::result<xmp_packet>::err(make_meta_error(
          errors::kMetadataInvalidJson, "properties must be an object"));
    }
    for (const auto& [k, v] : props->as_object()) {
      if (!v.is_string()) {
        return qcore::result<xmp_packet>::err(make_meta_error(
            errors::kMetadataInvalidJson,
            "XMP property values must be strings"));
      }
      auto prop_res = pkt.set_property(k, v.as_string());
      if (!prop_res.has_value()) {
        return qcore::result<xmp_packet>::err(prop_res.error());
      }
    }
  }

  return qcore::result<xmp_packet>::ok(std::move(pkt));
}

}  // namespace qcore::metadata
