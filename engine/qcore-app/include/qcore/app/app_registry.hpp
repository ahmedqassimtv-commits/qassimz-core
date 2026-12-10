// qcore::app — QASSIMZ suite application registry and bootstrap identity.
// Pure C++20 portable contract; no platform or third-party dependencies.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/result.hpp"

namespace qcore::app {

enum class app_category : std::uint8_t {
  manager,
  creative,
  utility,
  internal,
};

enum class maturity_level : std::uint8_t {
  l0,
  l1,
  l2,
  l3,
  l4,
  l5,
};

enum class app_status : std::uint8_t {
  active_on_main,
  planned,
  deferred,
};

struct app_descriptor {
  std::string id;
  std::string display_name;
  std::string adobe_equivalent;
  app_category category = app_category::creative;
  std::uint8_t wave = 0;
  maturity_level maturity = maturity_level::l0;
  app_status status = app_status::planned;
  std::optional<std::string> native_extension;
  std::string worker_profile;
  std::vector<std::string> engine_dependencies;
};

struct app_paths {
  std::filesystem::path root;
  std::filesystem::path data_dir;
  std::filesystem::path settings_dir;
  std::filesystem::path cache_dir;
  std::filesystem::path recovery_dir;
};

class app_registry {
 public:
  [[nodiscard]] static qcore::result<app_registry> parse_manifest(
      const std::string& json_text);

  [[nodiscard]] const std::string& schema_version() const noexcept {
    return schema_version_;
  }
  [[nodiscard]] const std::string& suite_name() const noexcept {
    return suite_name_;
  }
  [[nodiscard]] const std::vector<app_descriptor>& apps() const noexcept {
    return apps_;
  }

  [[nodiscard]] const app_descriptor* find_by_id(
      std::string_view app_id) const noexcept;
  [[nodiscard]] std::vector<const app_descriptor*> apps_in_wave(
      std::uint8_t wave) const;

 private:
  std::string schema_version_;
  std::string suite_name_;
  std::vector<app_descriptor> apps_;
};

// Validates that an application ID is strictly lowercase ASCII [a-z0-9-]
// (non-empty, no path separators or traversal characters).
[[nodiscard]] bool is_valid_app_id(std::string_view app_id) noexcept;

// Resolves deterministic isolated directories for a single application under
// `suite_root/<app_id>/...`. Rejects empty `suite_root` or invalid `app_id`.
[[nodiscard]] qcore::result<app_paths> resolve_app_paths(
    const std::filesystem::path& suite_root,
    std::string_view app_id);

}  // namespace qcore::app
