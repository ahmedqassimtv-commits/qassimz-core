// qcore::fonts — index parsing and validation (ORDER 66 section 2).
#include "qcore/fonts/index.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "qcore/fonts/errors.hpp"
#include "qcore/json/json.hpp"

namespace qcore::fonts {
namespace {

using qcore::error;
using qcore::make_error;
using qcore::result;

// Joins a JSON path with one more key. Built by append because clang-tidy's
// performance-inefficient-string-concatenation rejects "a" + b + "c" chains.
[[nodiscard]] std::string child(const std::string& base, std::string_view key) {
  std::string out;
  out.reserve(base.size() + 1 + key.size());
  out.append(base).append(".").append(key);
  return out;
}

[[nodiscard]] std::string weight_path(const std::string& family_id, int weight) {
  std::string out;
  out.reserve(24 + family_id.size());
  out.append("$.families.").append(family_id).append(".weights.").append(std::to_string(weight));
  return out;
}

[[nodiscard]] error invalid(const std::string& path, std::string_view why) {
  std::string message = "index invalid at ";
  message += path;
  message += ": ";
  message += why;
  return make_error(errors::kFontsIndexInvalid, std::move(message), errors::kCategory);
}

[[nodiscard]] bool is_lower_hex(std::string_view text) {
  if (text.empty()) return false;
  return std::all_of(text.begin(), text.end(), [](unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
  });
}

// A required string member. An absent key and a wrong type are different
// mistakes, and the message says which one happened.
[[nodiscard]] result<std::string> required_string(const qcore::json::value& object,
                                                  std::string_view key,
                                                  const std::string& path) {
  const qcore::json::value* found = object.find(key);
  if (found == nullptr) return result<std::string>::err(invalid(child(path, key), "missing"));
  if (!found->is_string()) return result<std::string>::err(invalid(child(path, key), "not a string"));
  return result<std::string>::ok(found->as_string());
}

[[nodiscard]] result<std::string> optional_string(const qcore::json::value& object,
                                                  std::string_view key,
                                                  const std::string& path) {
  const qcore::json::value* found = object.find(key);
  if (found == nullptr) return result<std::string>::ok(std::string{});
  if (!found->is_string()) return result<std::string>::err(invalid(child(path, key), "not a string"));
  return result<std::string>::ok(found->as_string());
}

[[nodiscard]] result<std::int64_t> required_integer(const qcore::json::value& object,
                                                    std::string_view key,
                                                    const std::string& path) {
  const qcore::json::value* found = object.find(key);
  if (found == nullptr) return result<std::int64_t>::err(invalid(child(path, key), "missing"));
  if (!found->is_number()) return result<std::int64_t>::err(invalid(child(path, key), "not a number"));
  auto exact = found->as_integer();
  if (!exact.has_value()) return result<std::int64_t>::err(invalid(child(path, key), "not an exact integer"));
  return exact;
}

[[nodiscard]] result<bool> required_boolean(const qcore::json::value& object,
                                            std::string_view key,
                                            const std::string& path) {
  const qcore::json::value* found = object.find(key);
  if (found == nullptr) return result<bool>::err(invalid(child(path, key), "missing"));
  if (!found->is_boolean()) return result<bool>::err(invalid(child(path, key), "not a boolean"));
  return result<bool>::ok(found->as_boolean());
}

[[nodiscard]] result<const qcore::json::value*> required_object(const qcore::json::value& object,
                                                                std::string_view key,
                                                                const std::string& path) {
  const qcore::json::value* found = object.find(key);
  if (found == nullptr) return result<const qcore::json::value*>::err(invalid(child(path, key), "missing"));
  if (!found->is_object()) return result<const qcore::json::value*>::err(invalid(child(path, key), "not an object"));
  return result<const qcore::json::value*>::ok(found);
}

// A weight key is the numeric weight written as a JSON object key, so it is
// read back as text and converted, never trusted as a number.
[[nodiscard]] bool parse_weight_key(std::string_view key, int& weight) {
  if (key.empty() || key.size() > 4) return false;
  int value = 0;
  for (char c : key) {
    if (c < '0' || c > '9') return false;
    value = value * 10 + (c - '0');
  }
  if (value < 1 || value > 1000) return false;
  weight = value;
  return true;
}

[[nodiscard]] result<licence> parse_licence(const qcore::json::value& family, const std::string& path) {
  auto object = required_object(family, "licence", path);
  if (!object.has_value()) return result<licence>::err(object.error());
  const qcore::json::value& value = *object.value();

  licence lic;
  const std::string base = path + ".licence";
  auto spdx = required_string(value, "spdx", base);
  if (!spdx.has_value()) return result<licence>::err(spdx.error());
  lic.spdx = spdx.value();
  auto name = required_string(value, "name", base);
  if (!name.has_value()) return result<licence>::err(name.error());
  lic.name = name.value();
  auto url = required_string(value, "url", base);
  if (!url.has_value()) return result<licence>::err(url.error());
  lic.url = url.value();
  auto file = required_string(value, "file", base);
  if (!file.has_value()) return result<licence>::err(file.error());
  lic.file = file.value();
  auto hash = required_string(value, "file_sha256", base);
  if (!hash.has_value()) return result<licence>::err(hash.error());
  lic.file_sha256 = hash.value();

  if (lic.spdx.empty()) return result<licence>::err(invalid(child(base, "spdx"), "empty"));
  if (lic.file.empty()) return result<licence>::err(invalid(child(base, "file"), "empty"));
  if (lic.file_sha256.size() != 64 || !is_lower_hex(lic.file_sha256)) {
    return result<licence>::err(invalid(child(base, "file_sha256"), "not 64 lowercase hex characters"));
  }
  return result<licence>::ok(std::move(lic));
}

[[nodiscard]] result<family_entry> parse_family(const std::string& id, const qcore::json::value& value,
                                                const std::string& path) {
  if (!value.is_object()) return result<family_entry>::err(invalid(path, "not an object"));

  family_entry family;
  family.id = id;

  auto name = required_string(value, "name", path);
  if (!name.has_value()) return result<family_entry>::err(name.error());
  family.name = name.value();
  auto name_ar = optional_string(value, "name_ar", path);
  if (!name_ar.has_value()) return result<family_entry>::err(name_ar.error());
  family.name_ar = name_ar.value();
  auto designer = optional_string(value, "designer", path);
  if (!designer.has_value()) return result<family_entry>::err(designer.error());
  family.designer = designer.value();
  auto languages = optional_string(value, "languages", path);
  if (!languages.has_value()) return result<family_entry>::err(languages.error());
  family.languages = languages.value();

  auto lic = parse_licence(value, path);
  if (!lic.has_value()) return result<family_entry>::err(lic.error());
  family.lic = lic.value();

  auto weights = required_object(value, "weights", path);
  if (!weights.has_value()) return result<family_entry>::err(weights.error());
  for (const auto& [key, slot] : weights.value()->as_object()) {
    int weight = 0;
    if (!parse_weight_key(key, weight)) {
      return result<family_entry>::err(invalid(child(child(path, "weights"), key), "not a weight between 1 and 1000"));
    }
    if (!slot.is_string() || slot.as_string().empty()) {
      return result<family_entry>::err(invalid(child(child(path, "weights"), key), "not a font id"));
    }
    family.weights.push_back(weight_slot{weight, slot.as_string()});
  }
  if (family.weights.empty()) return result<family_entry>::err(invalid(child(path, "weights"), "empty"));

  std::sort(family.weights.begin(), family.weights.end(),
            [](const weight_slot& a, const weight_slot& b) { return a.weight < b.weight; });
  for (std::size_t i = 1; i < family.weights.size(); ++i) {
    if (family.weights[i].weight == family.weights[i - 1].weight) {
      return result<family_entry>::err(invalid(child(path, "weights"), "duplicate weight"));
    }
  }
  return result<family_entry>::ok(std::move(family));
}

[[nodiscard]] result<font_entry> parse_font(const std::string& id, const qcore::json::value& value,
                                            const std::string& path) {
  if (!value.is_object()) return result<font_entry>::err(invalid(path, "not an object"));

  font_entry font;
  font.id = id;

  auto family = required_string(value, "family", path);
  if (!family.has_value()) return result<font_entry>::err(family.error());
  font.family = family.value();
  auto style = required_string(value, "style", path);
  if (!style.has_value()) return result<font_entry>::err(style.error());
  font.style = style.value();
  auto weight = required_integer(value, "weight", path);
  if (!weight.has_value()) return result<font_entry>::err(weight.error());
  if (weight.value() < 1 || weight.value() > 1000) {
    return result<font_entry>::err(invalid(child(path, "weight"), "outside 1-1000"));
  }
  font.weight = static_cast<int>(weight.value());
  auto width = required_integer(value, "width", path);
  if (!width.has_value()) return result<font_entry>::err(width.error());
  if (width.value() < 1) return result<font_entry>::err(invalid(child(path, "width"), "not positive"));
  font.width = static_cast<int>(width.value());
  auto italic = required_boolean(value, "italic", path);
  if (!italic.has_value()) return result<font_entry>::err(italic.error());
  font.italic = italic.value();
  auto postscript = required_string(value, "postscript_name", path);
  if (!postscript.has_value()) return result<font_entry>::err(postscript.error());
  font.postscript_name = postscript.value();
  auto format = required_string(value, "format", path);
  if (!format.has_value()) return result<font_entry>::err(format.error());
  font.format = format.value();
  if (font.format != "ttf" && font.format != "otf") {
    return result<font_entry>::err(invalid(child(path, "format"), "not ttf or otf"));
  }
  auto file = required_string(value, "file", path);
  if (!file.has_value()) return result<font_entry>::err(file.error());
  font.file = file.value();
  auto bytes = required_integer(value, "bytes", path);
  if (!bytes.has_value()) return result<font_entry>::err(bytes.error());
  if (bytes.value() <= 0) return result<font_entry>::err(invalid(child(path, "bytes"), "not positive"));
  font.bytes = static_cast<std::uint64_t>(bytes.value());
  auto sha = required_string(value, "sha256", path);
  if (!sha.has_value()) return result<font_entry>::err(sha.error());
  font.sha256 = sha.value();
  auto version = required_string(value, "font_version", path);
  if (!version.has_value()) return result<font_entry>::err(version.error());
  font.font_version = version.value();
  auto added = optional_string(value, "added_at", path);
  if (!added.has_value()) return result<font_entry>::err(added.error());
  font.added_at = added.value();

  const qcore::json::value* deprecated = value.find("deprecated");
  if (deprecated != nullptr) {
    if (!deprecated->is_boolean()) return result<font_entry>::err(invalid(child(path, "deprecated"), "not a boolean"));
    font.deprecated = deprecated->as_boolean();
  }

  if (font.sha256.size() != 64 || !is_lower_hex(font.sha256)) {
    return result<font_entry>::err(invalid(child(path, "sha256"), "not 64 lowercase hex characters"));
  }
  // Content addressing is checked, not assumed: the path must repeat the
  // hash, so a published file cannot be silently replaced (ORDER 66 2.1).
  std::string expected;
  expected.reserve(16 + font.sha256.size() + font.format.size());
  expected.append("files/").append(font.sha256, 0, 2).append("/").append(font.sha256).append(".").append(font.format);
  if (font.file != expected) {
    return result<font_entry>::err(invalid(child(path, "file"), "not the content-addressed path for its sha256"));
  }
  return result<font_entry>::ok(std::move(font));
}

[[nodiscard]] result<excluded_entry> parse_excluded(const std::string& id, const qcore::json::value& value,
                                                    const std::string& path) {
  if (!value.is_object()) return result<excluded_entry>::err(invalid(path, "not an object"));
  excluded_entry entry;
  entry.id = id;
  auto name = required_string(value, "name", path);
  if (!name.has_value()) return result<excluded_entry>::err(name.error());
  entry.name = name.value();
  auto reason = required_string(value, "reason", path);
  if (!reason.has_value()) return result<excluded_entry>::err(reason.error());
  entry.reason = reason.value();
  auto evidence = optional_string(value, "evidence", path);
  if (!evidence.has_value()) return result<excluded_entry>::err(evidence.error());
  entry.evidence = evidence.value();
  return result<excluded_entry>::ok(std::move(entry));
}

}  // namespace

index_snapshot::index_snapshot() noexcept(false) : data_(std::make_unique<index_data>()) {}

index_snapshot::index_snapshot(std::unique_ptr<index_data> data) : data_(std::move(data)) {}

index_snapshot::index_snapshot(const index_snapshot& other)
    : data_(std::make_unique<index_data>(*other.data_)) {}

index_snapshot& index_snapshot::operator=(const index_snapshot& other) {
  if (this != &other) data_ = std::make_unique<index_data>(*other.data_);
  return *this;
}

std::vector<std::string> index_snapshot::fonts_for_family(std::string_view family_id) const {
  std::vector<std::string> ids;
  const auto family = data_->families.find(std::string(family_id));
  if (family == data_->families.end()) return ids;
  ids.reserve(family->second.weights.size());
  for (const weight_slot& slot : family->second.weights) ids.push_back(slot.font_id);
  return ids;
}

bool index_snapshot::is_usable(std::string_view id) const {
  const auto font = data_->fonts.find(std::string(id));
  return font != data_->fonts.end() && !font->second.deprecated;
}

result<index_snapshot> parse_index(std::string_view text) {
  auto parsed = qcore::json::parse(std::string(text));
  if (!parsed.has_value()) {
    return result<index_snapshot>::err(
        make_error(errors::kFontsIndexInvalid, parsed.error().message, errors::kCategory));
  }
  const qcore::json::value& root = parsed.value();
  if (!root.is_object()) {
    return result<index_snapshot>::err(invalid("$", "not an object"));
  }

  auto schema = required_integer(root, "schema", "$");
  if (!schema.has_value()) return result<index_snapshot>::err(schema.error());
  if (schema.value() > kSupportedSchema) {
    std::string message = "index schema ";
    message.append(std::to_string(schema.value()))
        .append(" is newer than the supported schema ")
        .append(std::to_string(kSupportedSchema));
    return result<index_snapshot>::err(
        make_error(errors::kFontsSchemaUnsupported, std::move(message), errors::kCategory));
  }
  if (schema.value() != kSupportedSchema) {
    return result<index_snapshot>::err(invalid("$.schema", "not a supported schema number"));
  }

  auto data = std::make_unique<index_data>();
  data->schema = static_cast<int>(schema.value());

  auto library = required_string(root, "library", "$");
  if (!library.has_value()) return result<index_snapshot>::err(library.error());
  data->library = library.value();
  auto version = required_string(root, "library_version", "$");
  if (!version.has_value()) return result<index_snapshot>::err(version.error());
  data->library_version = version.value();
  auto generated = required_string(root, "generated_at", "$");
  if (!generated.has_value()) return result<index_snapshot>::err(generated.error());
  data->generated_at = generated.value();
  auto notice = optional_string(root, "notice", "$");
  if (!notice.has_value()) return result<index_snapshot>::err(notice.error());
  data->notice = notice.value();

  auto families = required_object(root, "families", "$");
  if (!families.has_value()) return result<index_snapshot>::err(families.error());
  for (const auto& [id, value] : families.value()->as_object()) {
    auto family = parse_family(id, value, "$.families." + id);
    if (!family.has_value()) return result<index_snapshot>::err(family.error());
    data->families.emplace(id, std::move(family).take_value());
  }

  auto fonts = required_object(root, "fonts", "$");
  if (!fonts.has_value()) return result<index_snapshot>::err(fonts.error());
  for (const auto& [id, value] : fonts.value()->as_object()) {
    auto font = parse_font(id, value, "$.fonts." + id);
    if (!font.has_value()) return result<index_snapshot>::err(font.error());
    font_entry entry = std::move(font).take_value();
    if (data->fonts.count(id) != 0) {
      return result<index_snapshot>::err(make_error(errors::kFontsDuplicateId, "duplicate font id: " + id,
                                                    errors::kCategory));
    }
    if (data->families.count(entry.family) == 0) {
      return result<index_snapshot>::err(invalid(child(child("$.fonts", id), "family"), "names no family in this index"));
    }
    data->fonts.emplace(id, std::move(entry));
  }

  // Every weight must resolve to a font of that family with that weight: the
  // index is only useful if the two halves agree.
  for (const auto& [family_id, family] : data->families) {
    for (const weight_slot& slot : family.weights) {
      const auto font = data->fonts.find(slot.font_id);
      if (font == data->fonts.end()) {
        return result<index_snapshot>::err(invalid(weight_path(family_id, slot.weight),
                                                   "names no font in this index"));
      }
      if (font->second.family != family_id) {
        return result<index_snapshot>::err(invalid(weight_path(family_id, slot.weight),
                                                   "names a font of another family"));
      }
      if (font->second.weight != slot.weight) {
        return result<index_snapshot>::err(invalid(weight_path(family_id, slot.weight),
                                                   "names a font of another weight"));
      }
    }
  }

  if (const qcore::json::value* excluded = root.find("excluded"); excluded != nullptr) {
    if (!excluded->is_object()) return result<index_snapshot>::err(invalid("$.excluded", "not an object"));
    for (const auto& [id, value] : excluded->as_object()) {
      auto entry = parse_excluded(id, value, "$.excluded." + id);
      if (!entry.has_value()) return result<index_snapshot>::err(entry.error());
      data->excluded.emplace(id, std::move(entry).take_value());
    }
  }

  return result<index_snapshot>::ok(index_snapshot(std::move(data)));
}

result<family_page> page_families(const index_snapshot& snapshot, std::string_view cursor, std::size_t limit) {
  if (limit == 0) limit = kDefaultPageSize;

  auto begin = snapshot.families().begin();
  if (!cursor.empty()) {
    const auto found = snapshot.families().find(std::string(cursor));
    if (found == snapshot.families().end()) {
      std::string message = "cursor names no family: ";
      message.append(cursor);
      return result<family_page>::err(
          make_error(errors::kFontsCursorInvalid, std::move(message), errors::kCategory));
    }
    begin = std::next(found);
  }

  family_page page;
  for (auto it = begin; it != snapshot.families().end(); ++it) {
    if (page.families.size() == limit) {
      page.has_more = true;
      page.next_cursor = page.families.back().id;
      break;
    }
    page.families.push_back(it->second);
  }
  return result<family_page>::ok(std::move(page));
}

}  // namespace qcore::fonts
