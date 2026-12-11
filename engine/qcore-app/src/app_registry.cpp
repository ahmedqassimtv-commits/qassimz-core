#include "qcore/app/app_registry.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/json/json.hpp"

namespace qcore::app {
namespace {

constexpr std::uint8_t kMaxWave = 5;

qcore::error make_invalid(std::string message) {
  return qcore::error{qcore::errors::kInvalidArgument, std::move(message),
                      "app"};
}

bool is_valid_semver(std::string_view text) noexcept {
  if (text.empty()) {
    return false;
  }
  int dots = 0;
  std::size_t segment_len = 0;
  for (const char ch : text) {
    if (ch == '.') {
      if (segment_len == 0) {
        return false;
      }
      ++dots;
      segment_len = 0;
    } else if (ch >= '0' && ch <= '9') {
      ++segment_len;
    } else {
      return false;
    }
  }
  return dots == 2 && segment_len > 0;
}

qcore::result<app_category> parse_category(std::string_view value) {
  if (value == "manager") {
    return qcore::result<app_category>::ok(app_category::manager);
  }
  if (value == "creative") {
    return qcore::result<app_category>::ok(app_category::creative);
  }
  if (value == "utility") {
    return qcore::result<app_category>::ok(app_category::utility);
  }
  if (value == "internal") {
    return qcore::result<app_category>::ok(app_category::internal);
  }
  return qcore::result<app_category>::err(
      make_invalid("unknown app category: " + std::string(value)));
}

qcore::result<maturity_level> parse_maturity(std::string_view value) {
  if (value == "L0") {
    return qcore::result<maturity_level>::ok(maturity_level::l0);
  }
  if (value == "L1") {
    return qcore::result<maturity_level>::ok(maturity_level::l1);
  }
  if (value == "L2") {
    return qcore::result<maturity_level>::ok(maturity_level::l2);
  }
  if (value == "L3") {
    return qcore::result<maturity_level>::ok(maturity_level::l3);
  }
  if (value == "L4") {
    return qcore::result<maturity_level>::ok(maturity_level::l4);
  }
  if (value == "L5") {
    return qcore::result<maturity_level>::ok(maturity_level::l5);
  }
  return qcore::result<maturity_level>::err(
      make_invalid("unknown maturity level: " + std::string(value)));
}

qcore::result<app_status> parse_status(std::string_view value) {
  if (value == "active_on_main") {
    return qcore::result<app_status>::ok(app_status::active_on_main);
  }
  if (value == "planned") {
    return qcore::result<app_status>::ok(app_status::planned);
  }
  if (value == "deferred") {
    return qcore::result<app_status>::ok(app_status::deferred);
  }
  return qcore::result<app_status>::err(
      make_invalid("unknown app status: " + std::string(value)));
}

qcore::result<std::string> require_non_empty_string(
    const qcore::json::value& obj,
    std::string_view key) {
  const qcore::json::value* field = obj.find(key);
  if (field == nullptr || !field->is_string() || field->as_string().empty()) {
    return qcore::result<std::string>::err(
        make_invalid("missing or invalid string field: " + std::string(key)));
  }
  return qcore::result<std::string>::ok(field->as_string());
}

qcore::result<app_descriptor> parse_app_entry(const qcore::json::value& entry) {
  if (!entry.is_object()) {
    return qcore::result<app_descriptor>::err(
        make_invalid("app entry must be a JSON object"));
  }

  auto id = require_non_empty_string(entry, "id");
  if (!id.has_value()) {
    return qcore::result<app_descriptor>::err(id.error());
  }
  if (!is_valid_app_id(id.value())) {
    return qcore::result<app_descriptor>::err(
        make_invalid("invalid app id: " + id.value()));
  }

  auto display_name = require_non_empty_string(entry, "displayName");
  if (!display_name.has_value()) {
    return qcore::result<app_descriptor>::err(display_name.error());
  }

  auto category_str = require_non_empty_string(entry, "category");
  if (!category_str.has_value()) {
    return qcore::result<app_descriptor>::err(category_str.error());
  }
  auto category = parse_category(category_str.value());
  if (!category.has_value()) {
    return qcore::result<app_descriptor>::err(category.error());
  }

  const qcore::json::value* wave_field = entry.find("wave");
  if (wave_field == nullptr || !wave_field->is_number()) {
    return qcore::result<app_descriptor>::err(
        make_invalid("missing or invalid integer field: wave"));
  }
  auto wave_int = wave_field->as_integer();
  if (!wave_int.has_value() || wave_int.value() < 0 ||
      wave_int.value() > static_cast<std::int64_t>(kMaxWave)) {
    return qcore::result<app_descriptor>::err(
        make_invalid("wave must be an integer between 0 and 5"));
  }

  auto maturity_str = require_non_empty_string(entry, "maturity");
  if (!maturity_str.has_value()) {
    return qcore::result<app_descriptor>::err(maturity_str.error());
  }
  auto maturity = parse_maturity(maturity_str.value());
  if (!maturity.has_value()) {
    return qcore::result<app_descriptor>::err(maturity.error());
  }

  auto status_str = require_non_empty_string(entry, "status");
  if (!status_str.has_value()) {
    return qcore::result<app_descriptor>::err(status_str.error());
  }
  auto status = parse_status(status_str.value());
  if (!status.has_value()) {
    return qcore::result<app_descriptor>::err(status.error());
  }

  auto worker_profile = require_non_empty_string(entry, "workerProfile");
  if (!worker_profile.has_value()) {
    return qcore::result<app_descriptor>::err(worker_profile.error());
  }

  app_descriptor desc;
  desc.id = std::move(id).take_value();
  desc.display_name = std::move(display_name).take_value();
  desc.category = category.value();
  desc.wave = static_cast<std::uint8_t>(wave_int.value());
  desc.maturity = maturity.value();
  desc.status = status.value();
  desc.worker_profile = std::move(worker_profile).take_value();

  if (const qcore::json::value* adobe = entry.find("adobeEquivalent");
      adobe != nullptr) {
    if (!adobe->is_string()) {
      return qcore::result<app_descriptor>::err(
          make_invalid("adobeEquivalent must be a string"));
    }
    desc.adobe_equivalent = adobe->as_string();
  }

  if (const qcore::json::value* ext = entry.find("nativeExtension");
      ext != nullptr && !ext->is_null()) {
    if (!ext->is_string() || ext->as_string().empty()) {
      return qcore::result<app_descriptor>::err(
          make_invalid("nativeExtension must be null or a non-empty string"));
    }
    desc.native_extension = ext->as_string();
  }

  if (const qcore::json::value* deps = entry.find("engineDependencies");
      deps != nullptr) {
    if (!deps->is_array()) {
      return qcore::result<app_descriptor>::err(
          make_invalid("engineDependencies must be an array of strings"));
    }
    desc.engine_dependencies.reserve(deps->as_array().size());
    for (const qcore::json::value& dep : deps->as_array()) {
      if (!dep.is_string() || dep.as_string().empty()) {
        return qcore::result<app_descriptor>::err(
            make_invalid("each engineDependency must be a non-empty string"));
      }
      desc.engine_dependencies.push_back(dep.as_string());
    }
  }

  return qcore::result<app_descriptor>::ok(std::move(desc));
}

}  // namespace

bool is_valid_app_id(std::string_view app_id) noexcept {
  if (app_id.empty()) {
    return false;
  }
  for (const char ch : app_id) {
    const bool is_lower = (ch >= 'a' && ch <= 'z');
    const bool is_digit = (ch >= '0' && ch <= '9');
    if (!is_lower && !is_digit && ch != '-') {
      return false;
    }
  }
  return true;
}

qcore::result<app_registry> app_registry::parse_manifest(
    const std::string& json_text) {
  auto parsed =
      qcore::json::parse(json_text, qcore::json::parse_options{true});
  if (!parsed.has_value()) {
    return qcore::result<app_registry>::err(parsed.error());
  }

  const qcore::json::value& root = parsed.value();
  if (!root.is_object()) {
    return qcore::result<app_registry>::err(
        make_invalid("manifest root must be a JSON object"));
  }

  auto schema_version = require_non_empty_string(root, "schemaVersion");
  if (!schema_version.has_value()) {
    return qcore::result<app_registry>::err(schema_version.error());
  }
  if (!is_valid_semver(schema_version.value())) {
    return qcore::result<app_registry>::err(
        make_invalid("schemaVersion must follow X.Y.Z semver"));
  }

  auto suite_name = require_non_empty_string(root, "suiteName");
  if (!suite_name.has_value()) {
    return qcore::result<app_registry>::err(suite_name.error());
  }

  const qcore::json::value* apps_field = root.find("apps");
  if (apps_field == nullptr || !apps_field->is_array() ||
      apps_field->as_array().empty()) {
    return qcore::result<app_registry>::err(
        make_invalid("manifest must contain a non-empty apps array"));
  }

  app_registry registry;
  registry.schema_version_ = std::move(schema_version).take_value();
  registry.suite_name_ = std::move(suite_name).take_value();
  registry.apps_.reserve(apps_field->as_array().size());

  std::unordered_set<std::string> seen_ids;
  seen_ids.reserve(apps_field->as_array().size());

  for (const qcore::json::value& entry : apps_field->as_array()) {
    auto app_res = parse_app_entry(entry);
    if (!app_res.has_value()) {
      return qcore::result<app_registry>::err(app_res.error());
    }
    auto desc = std::move(app_res).take_value();
    if (!seen_ids.insert(desc.id).second) {
      return qcore::result<app_registry>::err(
          make_invalid("duplicate app id in manifest: " + desc.id));
    }
    registry.apps_.push_back(std::move(desc));
  }

  return qcore::result<app_registry>::ok(std::move(registry));
}

const app_descriptor* app_registry::find_by_id(
    std::string_view app_id) const noexcept {
  for (const app_descriptor& app : apps_) {
    if (app.id == app_id) {
      return &app;
    }
  }
  return nullptr;
}

std::vector<const app_descriptor*> app_registry::apps_in_wave(
    std::uint8_t wave) const {
  std::vector<const app_descriptor*> matches;
  for (const app_descriptor& app : apps_) {
    if (app.wave == wave) {
      matches.push_back(&app);
    }
  }
  return matches;
}

qcore::result<app_paths> resolve_app_paths(
    const std::filesystem::path& suite_root,
    std::string_view app_id) {
  if (suite_root.empty()) {
    return qcore::result<app_paths>::err(
        make_invalid("suite_root path must not be empty"));
  }
  if (!is_valid_app_id(app_id)) {
    return qcore::result<app_paths>::err(
        make_invalid("invalid app_id for path resolution"));
  }

  app_paths paths;
  paths.root = suite_root / std::filesystem::path(app_id);
  paths.data_dir = paths.root / "data";
  paths.settings_dir = paths.root / "settings";
  paths.cache_dir = paths.root / "cache";
  paths.recovery_dir = paths.root / "recovery";
  return qcore::result<app_paths>::ok(std::move(paths));
}

}  // namespace qcore::app
