// qcore::color::preset — single-source-of-truth effect table, JSON
// preset parser/validator/serializer, and 12-preset catalogue (ORDER 64
// Stage 4).
#include "qcore/color/preset.hpp"

#include <array>
#include <cmath>
#include <cstddef>
#include <string>
#include <utility>

#include "qcore/color/errors.hpp"
#include "qcore/json/json.hpp"

namespace qcore::color {
namespace {

constexpr std::array<param_spec, 1> kExposureParams = {{
    {"stops", -5.0F, 5.0F, 0.0F},
}};

constexpr std::array<param_spec, 2> kContrastParams = {{
    {"amount", -100.0F, 100.0F, 0.0F},
    {"pivot", 0.01F, 1.0F, 0.18F},
}};

constexpr std::array<param_spec, 4> kToneRangeParams = {{
    {"highlights", -100.0F, 100.0F, 0.0F},
    {"shadows", -100.0F, 100.0F, 0.0F},
    {"whites", -100.0F, 100.0F, 0.0F},
    {"blacks", -100.0F, 100.0F, 0.0F},
}};

constexpr std::array<param_spec, 2> kWhiteBalanceParams = {{
    {"temperature", -100.0F, 100.0F, 0.0F},
    {"tint", -100.0F, 100.0F, 0.0F},
}};

constexpr std::array<param_spec, 2> kColourIntensityParams = {{
    {"saturation", 0.0F, 200.0F, 100.0F},
    {"vibrance", -100.0F, 100.0F, 0.0F},
}};

constexpr std::array<param_spec, 9> kWheelsParams = {{
    {"lift_r", -1.0F, 1.0F, 0.0F},
    {"lift_g", -1.0F, 1.0F, 0.0F},
    {"lift_b", -1.0F, 1.0F, 0.0F},
    {"gamma_r", 0.2F, 3.0F, 1.0F},
    {"gamma_g", 0.2F, 3.0F, 1.0F},
    {"gamma_b", 0.2F, 3.0F, 1.0F},
    {"gain_r", 0.0F, 4.0F, 1.0F},
    {"gain_g", 0.0F, 4.0F, 1.0F},
    {"gain_b", 0.0F, 4.0F, 1.0F},
}};

constexpr std::array<param_spec, 10> kHslQualifierParams = {{
    {"hue_center", 0.0F, 360.0F, 0.0F},
    {"hue_width", 1.0F, 180.0F, 30.0F},
    {"sat_min", 0.0F, 1.0F, 0.0F},
    {"sat_max", 0.0F, 1.0F, 1.0F},
    {"luma_min", 0.0F, 1.0F, 0.0F},
    {"luma_max", 0.0F, 1.0F, 1.0F},
    {"softness", 0.0F, 1.0F, 0.15F},
    {"hue_shift", -180.0F, 180.0F, 0.0F},
    {"sat_scale", 0.0F, 2.0F, 1.0F},
    {"luma_shift", -1.0F, 1.0F, 0.0F},
}};

constexpr std::array<param_spec, 4> kVignetteParams = {{
    {"amount", -5.0F, 5.0F, 0.0F},
    {"midpoint", 0.0F, 100.0F, 50.0F},
    {"roundness", -100.0F, 100.0F, 0.0F},
    {"feather", 0.0F, 100.0F, 50.0F},
}};

constexpr std::array<param_spec, 3> kGrainParams = {{
    {"amount", 0.0F, 100.0F, 0.0F},
    {"size", 0.5F, 4.0F, 1.0F},
    {"seed", 0.0F, 1000000.0F, 1.0F},
}};

constexpr std::array<param_spec, 2> kSharpenParams = {{
    {"amount", 0.0F, 100.0F, 0.0F},
    {"radius", 0.5F, 3.0F, 1.0F},
}};

constexpr std::array<effect_def, 11> kEffectDefs = {{
    {"exposure", "Exposure", kExposureParams, false},
    {"contrast", "Contrast", kContrastParams, false},
    {"tone_range", "Tone Range", kToneRangeParams, false},
    {"white_balance", "White Balance", kWhiteBalanceParams, false},
    {"colour_intensity", "Colour Intensity", kColourIntensityParams, false},
    {"curves", "RGB & Luma Curves", {}, true},
    {"wheels", "Three-Way Colour Wheels", kWheelsParams, false},
    {"hsl_qualifier", "HSL Qualifier", kHslQualifierParams, false},
    {"vignette", "Vignette", kVignetteParams, false},
    {"grain", "Film Grain", kGrainParams, false},
    {"sharpen", "Sharpen", kSharpenParams, false},
}};

bool is_valid_curve_channel(std::string_view ch) noexcept {
  return ch == "luma" || ch == "red" || ch == "green" || ch == "blue";
}

const param_spec* find_param(const effect_def& def,
                             std::string_view name) noexcept {
  for (const param_spec& spec : def.params) {
    if (spec.name == name) {
      return &spec;
    }
  }
  return nullptr;
}

preset make_catalogue_entry(std::string id, std::string name,
                            std::string family, std::string rationale,
                            working_space space,
                            std::vector<effect_node> effects,
                            std::string format = "png16") {
  preset p;
  p.schema_version = kPresetSchemaVersion;
  p.id = std::move(id);
  p.name = std::move(name);
  p.family = std::move(family);
  p.rationale = std::move(rationale);
  p.space = space;
  p.effects = std::move(effects);
  p.output.format = std::move(format);
  p.output.space = space;
  return p;
}

effect_node make_effect(std::string id,
                        std::vector<std::pair<std::string, float>> params) {
  effect_node node;
  node.id = std::move(id);
  node.enabled = true;
  node.params = std::move(params);
  return node;
}

std::vector<preset> build_catalogue() {
  std::vector<preset> items;
  items.reserve(12);

  // 1. Kodak 2383 Print Emulation (H&D toe + shoulder S-curve + cool shadows / warm highs)
  {
    effect_node curves;
    curves.id = "curves";
    curves.set_curve("luma", {{0.0F, 0.015F}, {0.25F, 0.21F}, {0.5F, 0.50F},
                              {0.78F, 0.83F}, {1.0F, 0.985F}});
    items.push_back(make_catalogue_entry(
        "kodak_2383_print", "Kodak 2383 Print", "film_emulation",
        "Derived from published Kodak 2383 print stock H&D toe/shoulder density "
        "response: lifted black toe (0.015), compressed shoulder (0.985), subtle "
        "cyan-blue shadow lift and warm highlight gain.",
        working_space::rec709,
        {make_effect("contrast", {{"amount", 18.0F}, {"pivot", 0.18F}}),
         make_effect("tone_range", {{"highlights", -12.0F}, {"shadows", -6.0F}}),
         std::move(curves),
         make_effect("wheels", {{"lift_r", -0.015F}, {"lift_g", 0.005F},
                                {"lift_b", 0.025F}, {"gain_r", 1.04F},
                                {"gain_g", 1.01F}, {"gain_b", 0.96F}}),
         make_effect("colour_intensity",
                     {{"saturation", 108.0F}, {"vibrance", 8.0F}}),
         make_effect("grain", {{"amount", 10.0F}, {"size", 1.0F}, {"seed", 2383.0F}})}));
  }

  // 2. Kodak Vision3 500T
  items.push_back(make_catalogue_entry(
      "vision3_500t", "Vision3 500T Tungsten", "film_emulation",
      "Tungsten-balanced negative curve: smooth highlight roll-off, rich midtone "
      "separation, moderate grain matching 500 ASA negative stock.",
      working_space::rec709,
      {make_effect("white_balance", {{"temperature", -14.0F}, {"tint", 2.0F}}),
       make_effect("tone_range", {{"highlights", -18.0F}, {"shadows", 10.0F}}),
       make_effect("contrast", {{"amount", 10.0F}, {"pivot", 0.18F}}),
       make_effect("colour_intensity", {{"saturation", 104.0F}, {"vibrance", 6.0F}}),
       make_effect("grain", {{"amount", 16.0F}, {"size", 1.2F}, {"seed", 500.0F}})}));

  // 3. Fuji Eterna 250D
  items.push_back(make_catalogue_entry(
      "fuji_eterna_250d", "Fuji Eterna 250D", "film_emulation",
      "Low-contrast daylight cinema negative with restrained saturation and "
      "emerald-leaning mid-greens.",
      working_space::rec709,
      {make_effect("contrast", {{"amount", -8.0F}, {"pivot", 0.18F}}),
       make_effect("tone_range", {{"highlights", -14.0F}, {"shadows", 12.0F}}),
       make_effect("wheels", {{"gamma_r", 0.98F}, {"gamma_g", 1.02F}, {"gamma_b", 0.99F}}),
       make_effect("colour_intensity", {{"saturation", 92.0F}, {"vibrance", 10.0F}}),
       make_effect("grain", {{"amount", 8.0F}, {"size", 0.9F}, {"seed", 250.0F}})}));

  // 4. Ilford HP5 B&W
  items.push_back(make_catalogue_entry(
      "ilford_hp5_bw", "Ilford HP5 Monochrome", "film_emulation",
      "Panchromatic monochrome emulation: zero chroma, classic S-curve contrast "
      "around 18% middle grey, and deterministic 400 ASA silver grain.",
      working_space::rec709,
      {make_effect("colour_intensity", {{"saturation", 0.0F}, {"vibrance", 0.0F}}),
       make_effect("contrast", {{"amount", 24.0F}, {"pivot", 0.18F}}),
       make_effect("tone_range", {{"highlights", -10.0F}, {"blacks", -12.0F}}),
       make_effect("grain", {{"amount", 22.0F}, {"size", 1.4F}, {"seed", 400.0F}})}));

  // 5. Cinestill 800T
  items.push_back(make_catalogue_entry(
      "cinestill_800t", "Cinestill 800T Night", "film_emulation",
      "High-speed night tungsten look with cool shadows, lifted halation-like "
      "warm highlights, and pronounced grain.",
      working_space::rec709,
      {make_effect("white_balance", {{"temperature", -22.0F}, {"tint", 6.0F}}),
       make_effect("contrast", {{"amount", 16.0F}, {"pivot", 0.18F}}),
       make_effect("wheels", {{"lift_b", 0.03F}, {"gain_r", 1.08F}, {"gain_b", 0.94F}}),
       make_effect("grain", {{"amount", 24.0F}, {"size", 1.5F}, {"seed", 800.0F}})}));

  // 6. Clean Neutral Rec.709
  items.push_back(make_catalogue_entry(
      "clean_neutral_709", "Clean Neutral Rec.709", "editorial",
      "Reference broadcast baseline: zero colour cast, light clarity sharpen, "
      "subtle highlight protection.",
      working_space::rec709,
      {make_effect("tone_range", {{"highlights", -6.0F}, {"shadows", 4.0F}}),
       make_effect("sharpen", {{"amount", 15.0F}, {"radius", 1.0F}})}));

  // 7. Daylight Warmth
  items.push_back(make_catalogue_entry(
      "daylight_warmth", "Daylight Warmth", "editorial",
      "Bradford daylight-locus shift toward golden hour (~5400 K equivalent) "
      "with vibrance protecting skin tones.",
      working_space::rec709,
      {make_effect("white_balance", {{"temperature", 24.0F}, {"tint", 3.0F}}),
       make_effect("exposure", {{"stops", 0.2F}}),
       make_effect("colour_intensity", {{"saturation", 102.0F}, {"vibrance", 18.0F}})}));

  // 8. Cool Shadows Teal-Orange
  items.push_back(make_catalogue_entry(
      "teal_orange_cinema", "Teal & Orange Cinema", "editorial",
      "Split-tone separation using three-way wheels: cool cyan shadow lift "
      "balanced against warm amber gain.",
      working_space::rec709,
      {make_effect("contrast", {{"amount", 14.0F}, {"pivot", 0.18F}}),
       make_effect("wheels", {{"lift_r", -0.025F}, {"lift_g", 0.01F}, {"lift_b", 0.035F},
                              {"gain_r", 1.07F}, {"gain_g", 1.01F}, {"gain_b", 0.91F}}),
       make_effect("vignette", {{"amount", -0.8F}, {"midpoint", 55.0F}, {"feather", 65.0F}})}));

  // 9. High-Key Airy
  items.push_back(make_catalogue_entry(
      "high_key_airy", "High-Key Airy", "editorial",
      "Bright commercial look: +0.5 stop exposure, lifted shadows, gentle "
      "highlight roll-off, pastel vibrance.",
      working_space::rec709,
      {make_effect("exposure", {{"stops", 0.5F}}),
       make_effect("tone_range", {{"highlights", -16.0F}, {"shadows", 24.0F}, {"whites", 10.0F}}),
       make_effect("colour_intensity", {{"saturation", 94.0F}, {"vibrance", 14.0F}})}));

  // 10. Moody Low-Key
  items.push_back(make_catalogue_entry(
      "moody_low_key", "Moody Low-Key", "editorial",
      "Underexposed dramatic look (-0.4 stops), deepened blacks, cool tint, "
      "and soft elliptical vignette.",
      working_space::rec709,
      {make_effect("exposure", {{"stops", -0.4F}}),
       make_effect("contrast", {{"amount", 20.0F}, {"pivot", 0.18F}}),
       make_effect("tone_range", {{"blacks", -18.0F}, {"highlights", -10.0F}}),
       make_effect("white_balance", {{"temperature", -10.0F}, {"tint", -2.0F}}),
       make_effect("vignette", {{"amount", -1.4F}, {"midpoint", 45.0F}, {"feather", 70.0F}})}));

  // 11. Rec.2100 PQ HDR Master
  items.push_back(make_catalogue_entry(
      "hdr_rec2100_pq", "Rec.2100 PQ Master", "hdr",
      "Linear-light HDR mastering grade in Rec.2100 PQ (1.0 = 203 cd/m^2) "
      "preserving specular headroom above reference white.",
      working_space::rec2100_pq,
      {make_effect("contrast", {{"amount", 12.0F}, {"pivot", 0.18F}}),
       make_effect("colour_intensity", {{"saturation", 105.0F}, {"vibrance", 10.0F}})},
      "png16"));

  // 12. Rec.2100 HLG Broadcast
  items.push_back(make_catalogue_entry(
      "hdr_rec2100_hlg", "Rec.2100 HLG Broadcast", "hdr",
      "Broadcast HDR look in Rec.2100 HLG (1.0 = 203 cd/m^2) with controlled "
      "highlight knee for SDR-compatible display rendering.",
      working_space::rec2100_hlg,
      {make_effect("tone_range", {{"highlights", -12.0F}, {"shadows", 8.0F}}),
       make_effect("sharpen", {{"amount", 12.0F}, {"radius", 1.0F}})},
      "png16"));

  return items;
}

}  // namespace

std::span<const effect_def> effect_defs() noexcept { return kEffectDefs; }

const effect_def* find_effect_def(std::string_view id) noexcept {
  for (const effect_def& def : kEffectDefs) {
    if (def.id == id) {
      return &def;
    }
  }
  return nullptr;
}

bool is_supported_output_format(std::string_view format) noexcept {
  return format == "png16" || format == "png8" || format == "tiff16" ||
         format == "psd16" || format == "psd32f" || format == "jpeg8";
}

qcore::result<void> validate_preset(const preset& p) {
  if (p.schema_version != kPresetSchemaVersion) {
    return qcore::result<void>::err(errors::make_error(
        errors::kUnsupportedSchemaVersion,
        "unsupported preset schema_version: " +
            std::to_string(p.schema_version)));
  }
  if (p.id.empty()) {
    return qcore::result<void>::err(
        errors::make_error(errors::kMissingField, "preset id is required"));
  }
  if (!is_supported_output_format(p.output.format)) {
    return qcore::result<void>::err(errors::make_error(
        errors::kUnsupportedOutputFormat,
        "output format cannot be encoded by this build: " + p.output.format));
  }
  if (p.output.jpeg_quality < 1 || p.output.jpeg_quality > 100) {
    return qcore::result<void>::err(errors::make_error(
        errors::kParameterOutOfRange, "jpeg_quality must be in [1, 100]"));
  }

  for (const effect_node& node : p.effects) {
    const effect_def* def = find_effect_def(node.id);
    if (def == nullptr) {
      return qcore::result<void>::err(errors::make_error(
          errors::kUnknownEffect, "unknown effect id: " + node.id));
    }
    for (const auto& [param_name, param_val] : node.params) {
      const param_spec* spec = find_param(*def, param_name);
      if (spec == nullptr) {
        return qcore::result<void>::err(errors::make_error(
            errors::kInvalidPreset,
            "unknown parameter '" + param_name + "' on effect '" + node.id +
                "'"));
      }
      if (!std::isfinite(param_val) || param_val < spec->min_value ||
          param_val > spec->max_value) {
        return qcore::result<void>::err(errors::make_error(
            errors::kParameterOutOfRange,
            "parameter '" + param_name + "' on effect '" + node.id +
                "' is out of declared range"));
      }
    }
    if (!node.curves.empty() && !def->accepts_curves) {
      return qcore::result<void>::err(errors::make_error(
          errors::kInvalidPreset,
          "effect '" + node.id + "' does not accept curves"));
    }
    for (const auto& [channel, pts] : node.curves) {
      if (!is_valid_curve_channel(channel)) {
        return qcore::result<void>::err(errors::make_error(
            errors::kInvalidPreset, "unknown curve channel: " + channel));
      }
      if (pts.size() < 2) {
        return qcore::result<void>::err(errors::make_error(
            errors::kInvalidPreset,
            "curve '" + channel + "' must contain at least 2 points"));
      }
      float prev_x = -1.0F;
      for (const curve_point& pt : pts) {
        if (!std::isfinite(pt.x) || !std::isfinite(pt.y) || pt.x < 0.0F ||
            pt.x > 1.0F || pt.y < 0.0F || pt.y > 4.0F || pt.x <= prev_x) {
          return qcore::result<void>::err(errors::make_error(
              errors::kParameterOutOfRange,
              "curve '" + channel + "' points must be strictly increasing "
              "with x in [0, 1] and y in [0, 4]"));
        }
        prev_x = pt.x;
      }
    }
  }
  return qcore::result<void>::ok();
}

qcore::result<preset> parse_preset(std::string_view json_text) {
  const auto parsed = qcore::json::parse(
      std::string(json_text), qcore::json::parse_options{.allow_arrays = true});
  if (!parsed.has_value() || !parsed.value().is_object()) {
    return qcore::result<preset>::err(errors::make_error(
        errors::kInvalidPreset,
        parsed.has_value() ? "preset root must be a JSON object"
                           : parsed.error().message));
  }
  const qcore::json::value& root = parsed.value();

  const qcore::json::value* ver_val = root.find("schema_version");
  if (ver_val == nullptr || !ver_val->is_number()) {
    return qcore::result<preset>::err(errors::make_error(
        errors::kMissingField, "missing numeric 'schema_version'"));
  }
  const double raw_ver = ver_val->as_number();
  if (raw_ver < 0.0 || std::floor(raw_ver) != raw_ver) {
    return qcore::result<preset>::err(errors::make_error(
        errors::kUnsupportedSchemaVersion, "invalid schema_version"));
  }

  const qcore::json::value* id_val = root.find("id");
  if (id_val == nullptr || !id_val->is_string() || id_val->as_string().empty()) {
    return qcore::result<preset>::err(
        errors::make_error(errors::kMissingField, "missing string 'id'"));
  }

  preset p;
  p.schema_version = static_cast<std::uint32_t>(raw_ver);
  p.id = id_val->as_string();
  if (const auto* name_val = root.find("name");
      name_val != nullptr && name_val->is_string()) {
    p.name = name_val->as_string();
  }
  if (const auto* fam_val = root.find("family");
      fam_val != nullptr && fam_val->is_string()) {
    p.family = fam_val->as_string();
  }
  if (const auto* rat_val = root.find("rationale");
      rat_val != nullptr && rat_val->is_string()) {
    p.rationale = rat_val->as_string();
  }
  if (const auto* sp_val = root.find("working_space"); sp_val != nullptr) {
    if (!sp_val->is_string()) {
      return qcore::result<preset>::err(errors::make_error(
          errors::kInvalidPreset, "'working_space' must be a string"));
    }
    const auto sp = parse_working_space(sp_val->as_string());
    if (!sp.has_value()) {
      return qcore::result<preset>::err(errors::make_error(
          errors::kInvalidPreset,
          "unknown working_space: " + sp_val->as_string()));
    }
    p.space = sp.value();
  }

  const qcore::json::value* out_val = root.find("output");
  if (out_val == nullptr || !out_val->is_object()) {
    return qcore::result<preset>::err(
        errors::make_error(errors::kMissingField, "missing object 'output'"));
  }
  const qcore::json::value* fmt_val = out_val->find("format");
  if (fmt_val == nullptr || !fmt_val->is_string()) {
    return qcore::result<preset>::err(errors::make_error(
        errors::kMissingField, "missing string 'output.format'"));
  }
  p.output.format = fmt_val->as_string();
  p.output.space = p.space;
  if (const auto* out_sp = out_val->find("working_space"); out_sp != nullptr) {
    if (!out_sp->is_string()) {
      return qcore::result<preset>::err(errors::make_error(
          errors::kInvalidPreset, "'output.working_space' must be a string"));
    }
    const auto sp = parse_working_space(out_sp->as_string());
    if (!sp.has_value()) {
      return qcore::result<preset>::err(errors::make_error(
          errors::kInvalidPreset,
          "unknown output.working_space: " + out_sp->as_string()));
    }
    p.output.space = sp.value();
  }
  if (const auto* q_val = out_val->find("jpeg_quality");
      q_val != nullptr && q_val->is_number()) {
    const double q = q_val->as_number();
    if (q < 0.0 || q > 100.0) {
      return qcore::result<preset>::err(errors::make_error(
          errors::kParameterOutOfRange, "jpeg_quality out of range"));
    }
    p.output.jpeg_quality = static_cast<std::uint32_t>(q);
  }

  const qcore::json::value* fx_val = root.find("effects");
  if (fx_val == nullptr || !fx_val->is_array()) {
    return qcore::result<preset>::err(
        errors::make_error(errors::kMissingField, "missing array 'effects'"));
  }
  for (const qcore::json::value& entry : fx_val->as_array()) {
    if (!entry.is_object()) {
      return qcore::result<preset>::err(errors::make_error(
          errors::kInvalidPreset, "each effect entry must be an object"));
    }
    const qcore::json::value* eid = entry.find("id");
    if (eid == nullptr || !eid->is_string()) {
      return qcore::result<preset>::err(errors::make_error(
          errors::kMissingField, "effect entry missing string 'id'"));
    }
    effect_node node;
    node.id = eid->as_string();
    if (const auto* en = entry.find("enabled");
        en != nullptr && en->is_boolean()) {
      node.enabled = en->as_boolean();
    }
    if (const auto* params_val = entry.find("params"); params_val != nullptr) {
      if (!params_val->is_object()) {
        return qcore::result<preset>::err(errors::make_error(
            errors::kInvalidPreset, "'params' must be an object"));
      }
      for (const auto& [k, v] : params_val->as_object()) {
        if (!v.is_number()) {
          return qcore::result<preset>::err(errors::make_error(
              errors::kInvalidPreset,
              "parameter '" + k + "' must be numeric"));
        }
        node.set_param(k, static_cast<float>(v.as_number()));
      }
    }
    if (const auto* curves_val = entry.find("curves"); curves_val != nullptr) {
      if (!curves_val->is_object()) {
        return qcore::result<preset>::err(errors::make_error(
            errors::kInvalidPreset, "'curves' must be an object"));
      }
      for (const auto& [ch, pts_val] : curves_val->as_object()) {
        if (!pts_val.is_array()) {
          return qcore::result<preset>::err(errors::make_error(
              errors::kInvalidPreset, "curve '" + ch + "' must be an array"));
        }
        std::vector<curve_point> pts;
        for (const qcore::json::value& pt_val : pts_val.as_array()) {
          if (!pt_val.is_array() || pt_val.as_array().size() != 2 ||
              !pt_val.as_array()[0].is_number() ||
              !pt_val.as_array()[1].is_number()) {
            return qcore::result<preset>::err(errors::make_error(
                errors::kInvalidPreset,
                "each curve point must be a [x, y] numeric array"));
          }
          pts.push_back({static_cast<float>(pt_val.as_array()[0].as_number()),
                         static_cast<float>(pt_val.as_array()[1].as_number())});
        }
        node.set_curve(ch, std::move(pts));
      }
    }
    p.effects.push_back(std::move(node));
  }

  const auto valid = validate_preset(p);
  if (!valid.has_value()) {
    return qcore::result<preset>::err(valid.error());
  }
  return qcore::result<preset>::ok(std::move(p));
}

std::string serialize_preset(const preset& p) {
  using qcore::json::value;
  value::array_type effects_arr;
  effects_arr.reserve(p.effects.size());
  for (const effect_node& node : p.effects) {
    value::object_type fx_obj;
    fx_obj.emplace_back("id", value::string(node.id));
    fx_obj.emplace_back("enabled", value::boolean(node.enabled));
    if (!node.params.empty()) {
      value::object_type params_obj;
      for (const auto& [k, v] : node.params) {
        params_obj.emplace_back(k, value::number(static_cast<double>(v)));
      }
      fx_obj.emplace_back("params", value::object(std::move(params_obj)));
    }
    if (!node.curves.empty()) {
      value::object_type curves_obj;
      for (const auto& [ch, pts] : node.curves) {
        value::array_type pts_arr;
        for (const curve_point& pt : pts) {
          pts_arr.push_back(
              value::array({value::number(static_cast<double>(pt.x)),
                            value::number(static_cast<double>(pt.y))}));
        }
        curves_obj.emplace_back(ch, value::array(std::move(pts_arr)));
      }
      fx_obj.emplace_back("curves", value::object(std::move(curves_obj)));
    }
    effects_arr.push_back(value::object(std::move(fx_obj)));
  }

  value::object_type out_obj;
  out_obj.emplace_back("format", value::string(p.output.format));
  out_obj.emplace_back(
      "working_space",
      value::string(std::string(working_space_name(p.output.space))));
  out_obj.emplace_back("jpeg_quality",
                       value::unsigned_integer(p.output.jpeg_quality));

  value::object_type root;
  root.emplace_back("schema_version",
                    value::unsigned_integer(p.schema_version));
  root.emplace_back("id", value::string(p.id));
  root.emplace_back("name", value::string(p.name));
  root.emplace_back("family", value::string(p.family));
  root.emplace_back("rationale", value::string(p.rationale));
  root.emplace_back("working_space",
                    value::string(std::string(working_space_name(p.space))));
  root.emplace_back("effects", value::array(std::move(effects_arr)));
  root.emplace_back("output", value::object(std::move(out_obj)));
  return value::object(std::move(root)).to_string();
}

const std::vector<preset>& catalogue_presets() {
  static const std::vector<preset> kCatalogue = build_catalogue();
  return kCatalogue;
}

std::optional<preset> find_catalogue_preset(std::string_view id) {
  for (const preset& item : catalogue_presets()) {
    if (item.id == id) {
      return item;
    }
  }
  return std::nullopt;
}

}  // namespace qcore::color
