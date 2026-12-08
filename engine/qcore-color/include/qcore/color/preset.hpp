// qcore::color::preset — versioned preset schema, single-source-of-truth
// effect definitions, strict validator, and 12-preset catalogue (ORDER 64
// Stage 4).
#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qcore/color/colour_space.hpp"
#include "qcore/result.hpp"

namespace qcore::color {

inline constexpr std::uint32_t kPresetSchemaVersion = 1;

struct param_spec {
  std::string_view name;
  float min_value = 0.0F;
  float max_value = 0.0F;
  float default_value = 0.0F;
};

struct effect_def {
  std::string_view id;
  std::string_view display_name;
  std::span<const param_spec> params;
  bool accepts_curves = false;
};

// Single source of truth for all supported effect IDs and parameter ranges,
// read by both validate_preset() and the evaluator.
[[nodiscard]] std::span<const effect_def> effect_defs() noexcept;
[[nodiscard]] const effect_def* find_effect_def(std::string_view id) noexcept;

struct curve_point {
  float x = 0.0F;
  float y = 0.0F;
};

struct effect_node {
  std::string id;
  bool enabled = true;
  std::vector<std::pair<std::string, float>> params;
  // Optional curve point lists for the "curves" effect: keys are
  // "luma", "red", "green", "blue".
  std::vector<std::pair<std::string, std::vector<curve_point>>> curves;

  void set_param(std::string_view key, float value) {
    for (auto& [k, v] : params) {
      if (k == key) {
        v = value;
        return;
      }
    }
    params.emplace_back(std::string(key), value);
  }

  [[nodiscard]] const float* find_param(std::string_view key) const noexcept {
    for (const auto& [k, v] : params) {
      if (k == key) {
        return &v;
      }
    }
    return nullptr;
  }

  void set_curve(std::string_view channel, std::vector<curve_point> pts) {
    for (auto& [ch, existing] : curves) {
      if (ch == channel) {
        existing = std::move(pts);
        return;
      }
    }
    curves.emplace_back(std::string(channel), std::move(pts));
  }

  [[nodiscard]] const std::vector<curve_point>* find_curve(
      std::string_view channel) const noexcept {
    for (const auto& [ch, pts] : curves) {
      if (ch == channel) {
        return &pts;
      }
    }
    return nullptr;
  }
};

struct output_descriptor {
  // Supported still-image targets in this build:
  // "png16", "png8", "tiff16", "psd16", "psd32f", "jpeg8".
  // Any unsupported format (e.g. video codecs) is rejected at parse/validate
  // time with errors::kUnsupportedOutputFormat.
  std::string format = "png16";
  working_space space = working_space::rec709;
  std::uint32_t jpeg_quality = 95;
};

struct preset {
  std::uint32_t schema_version = kPresetSchemaVersion;
  std::string id;
  std::string name;
  std::string family;
  std::string rationale;
  working_space space = working_space::rec709;
  std::vector<effect_node> effects;
  output_descriptor output;
};

[[nodiscard]] bool is_supported_output_format(std::string_view format) noexcept;
[[nodiscard]] qcore::result<void> validate_preset(const preset& p);
[[nodiscard]] qcore::result<preset> parse_preset(std::string_view json_text);
[[nodiscard]] std::string serialize_preset(const preset& p);

// Twelve documented catalogue presets across film emulations, editorial looks,
// and HDR targets.
[[nodiscard]] const std::vector<preset>& catalogue_presets();
[[nodiscard]] std::optional<preset> find_catalogue_preset(std::string_view id);

}  // namespace qcore::color
