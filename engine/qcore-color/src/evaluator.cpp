// qcore::color::evaluator — deterministic linear-light f32 effect chain
// evaluator (ORDER 64 Stage 5).
#include "qcore/color/evaluator.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/color/colour_space.hpp"
#include "qcore/color/errors.hpp"

namespace qcore::color {
namespace {

float param_or(const effect_node& node, std::string_view key,
               float fallback) noexcept {
  const auto it = node.params.find(std::string(key));
  if (it == node.params.end()) {
    return fallback;
  }
  return it->second;
}

float smoothstep(float edge0, float edge1, float x) noexcept {
  if (edge1 <= edge0) {
    return x >= edge1 ? 1.0F : 0.0F;
  }
  const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0F, 1.0F);
  return t * t * (3.0F - 2.0F * t);
}

// Monotone cubic Hermite (Fritsch-Carlson) curve evaluation over sorted
// control points; linear extrapolation above 1.0 preserves HDR headroom
// without clamping.
float eval_curve(const std::vector<curve_point>& pts, float x) noexcept {
  if (pts.size() < 2) {
    return x;
  }
  if (x <= pts.front().x) {
    return pts.front().y;
  }
  if (x >= pts.back().x) {
    const std::size_t n = pts.size();
    const float dx = std::max(pts[n - 1].x - pts[n - 2].x, 1e-5F);
    const float slope = (pts[n - 1].y - pts[n - 2].y) / dx;
    return pts.back().y + slope * (x - pts.back().x);
  }

  std::size_t seg = 0;
  while (seg + 2 < pts.size() && pts[seg + 1].x < x) {
    ++seg;
  }
  const float x0 = pts[seg].x;
  const float x1 = pts[seg + 1].x;
  const float y0 = pts[seg].y;
  const float y1 = pts[seg + 1].y;
  const float h = std::max(x1 - x0, 1e-6F);
  const float d = (y1 - y0) / h;

  auto secant = [&](std::size_t idx) -> float {
    const float dx = std::max(pts[idx + 1].x - pts[idx].x, 1e-6F);
    return (pts[idx + 1].y - pts[idx].y) / dx;
  };

  float m0 = d;
  if (seg > 0) {
    const float d_prev = secant(seg - 1);
    m0 = (d_prev * d <= 0.0F) ? 0.0F : 0.5F * (d_prev + d);
  }
  float m1 = d;
  if (seg + 2 < pts.size()) {
    const float d_next = secant(seg + 1);
    m1 = (d * d_next <= 0.0F) ? 0.0F : 0.5F * (d + d_next);
  }

  const float t = (x - x0) / h;
  const float t2 = t * t;
  const float t3 = t2 * t;
  const float h00 = 2.0F * t3 - 3.0F * t2 + 1.0F;
  const float h10 = t3 - 2.0F * t2 + t;
  const float h01 = -2.0F * t3 + 3.0F * t2;
  const float h11 = t3 - t2;
  return h00 * y0 + h10 * h * m0 + h01 * y1 + h11 * h * m1;
}

// Deterministic SplitMix64 hash -> [-1, 1] noise for repeatable film grain.
float deterministic_grain_noise(std::uint32_t x, std::uint32_t y,
                                std::uint64_t seed) noexcept {
  std::uint64_t z =
      (static_cast<std::uint64_t>(y) << 32U) ^ static_cast<std::uint64_t>(x) ^
      (seed * 0x9E3779B97F4A7C15ULL);
  z = (z ^ (z >> 30U)) * 0xBF58476D1CE4E5B9ULL;
  z = (z ^ (z >> 27U)) * 0x94D049BB133111EBULL;
  z = z ^ (z >> 31U);
  const float u = static_cast<float>(z & 0xFFFFFFULL) / 16777215.0F;
  return u * 2.0F - 1.0F;
}

struct hsl_pixel {
  float h = 0.0F;  // degrees [0, 360)
  float s = 0.0F;
  float l = 0.0F;
};

hsl_pixel rgb_to_hsl(rgb_f32 rgb) noexcept {
  const float r = std::clamp(rgb.r, 0.0F, 1.0F);
  const float g = std::clamp(rgb.g, 0.0F, 1.0F);
  const float b = std::clamp(rgb.b, 0.0F, 1.0F);
  const float cmax = std::max({r, g, b});
  const float cmin = std::min({r, g, b});
  const float delta = cmax - cmin;
  const float l = 0.5F * (cmax + cmin);
  float s = 0.0F;
  if (delta > 1e-6F) {
    const float denom = 1.0F - std::abs(2.0F * l - 1.0F);
    s = denom > 1e-6F ? std::clamp(delta / denom, 0.0F, 1.0F) : 0.0F;
  }
  float h = 0.0F;
  if (delta > 1e-6F) {
    if (cmax == r) {
      h = 60.0F * std::fmod((g - b) / delta, 6.0F);
    } else if (cmax == g) {
      h = 60.0F * ((b - r) / delta + 2.0F);
    } else {
      h = 60.0F * ((r - g) / delta + 4.0F);
    }
    if (h < 0.0F) {
      h += 360.0F;
    }
  }
  return {h, s, l};
}

rgb_f32 hsl_to_rgb(hsl_pixel hsl) noexcept {
  const float c = (1.0F - std::abs(2.0F * hsl.l - 1.0F)) * hsl.s;
  const float h_wrap = std::fmod(std::fmod(hsl.h, 360.0F) + 360.0F, 360.0F);
  const float x = c * (1.0F - std::abs(std::fmod(h_wrap / 60.0F, 2.0F) - 1.0F));
  const float m = hsl.l - 0.5F * c;
  rgb_f32 base{};
  if (h_wrap < 60.0F) {
    base = {c, x, 0.0F};
  } else if (h_wrap < 120.0F) {
    base = {x, c, 0.0F};
  } else if (h_wrap < 180.0F) {
    base = {0.0F, c, x};
  } else if (h_wrap < 240.0F) {
    base = {0.0F, x, c};
  } else if (h_wrap < 300.0F) {
    base = {x, 0.0F, c};
  } else {
    base = {c, 0.0F, x};
  }
  return {base.r + m, base.g + m, base.b + m};
}

void apply_exposure(linear_image& img, const effect_node& node) noexcept {
  const float stops = param_or(node, "stops", 0.0F);
  if (std::abs(stops) < 1e-6F) {
    return;
  }
  const float gain = std::exp2(stops);
  for (std::size_t i = 0; i < img.rgba.size(); i += 4) {
    img.rgba[i + 0] *= gain;
    img.rgba[i + 1] *= gain;
    img.rgba[i + 2] *= gain;
  }
}

void apply_contrast(linear_image& img, const effect_node& node) noexcept {
  const float amount = param_or(node, "amount", 0.0F);
  const float pivot = param_or(node, "pivot", 0.18F);
  if (std::abs(amount) < 1e-6F) {
    return;
  }
  // Power-law contrast in linear light around pivot: out = pivot * (in/pivot)^k
  const float k = std::exp2(amount / 100.0F);
  for (std::size_t i = 0; i < img.rgba.size(); i += 4) {
    for (std::size_t c = 0; c < 3; ++c) {
      const float v = img.rgba[i + c];
      if (v > 0.0F) {
        img.rgba[i + c] = pivot * std::pow(v / pivot, k);
      }
    }
  }
}

void apply_tone_range(linear_image& img, const effect_node& node) noexcept {
  const float highlights = param_or(node, "highlights", 0.0F) / 100.0F;
  const float shadows = param_or(node, "shadows", 0.0F) / 100.0F;
  const float whites = param_or(node, "whites", 0.0F) / 100.0F;
  const float blacks = param_or(node, "blacks", 0.0F) / 100.0F;
  if (std::abs(highlights) < 1e-6F && std::abs(shadows) < 1e-6F &&
      std::abs(whites) < 1e-6F && std::abs(blacks) < 1e-6F) {
    return;
  }
  for (std::size_t i = 0; i < img.rgba.size(); i += 4) {
    const rgb_f32 px{img.rgba[i], img.rgba[i + 1], img.rgba[i + 2]};
    const float y = std::max(linear_luma(px, img.space), 0.0F);
    // Range-limited smooth masks in linear light:
    // shadows: [0.0, 0.25], highlights: [0.25, 1.5], blacks: [0.0, 0.10], whites: [0.65, 2.0]
    const float w_shadow = 1.0F - smoothstep(0.02F, 0.28F, y);
    const float w_high = smoothstep(0.22F, 1.05F, y);
    const float w_black = 1.0F - smoothstep(0.0F, 0.10F, y);
    const float w_white = smoothstep(0.60F, 1.40F, y);

    // Highlights compression preserves local contrast rather than hard-clipping.
    const float delta_stops = highlights * 0.85F * w_high +
                              shadows * 0.90F * w_shadow +
                              whites * 0.60F * w_white +
                              blacks * 0.65F * w_black;
    const float scale = std::exp2(delta_stops);
    img.rgba[i + 0] = px.r * scale;
    img.rgba[i + 1] = px.g * scale;
    img.rgba[i + 2] = px.b * scale;
  }
}

void apply_white_balance(linear_image& img, const effect_node& node) noexcept {
  const white_balance_params wb{param_or(node, "temperature", 0.0F),
                                param_or(node, "tint", 0.0F)};
  const mat3f mat = build_bradford_wb_matrix(wb, img.space);
  for (std::size_t i = 0; i < img.rgba.size(); i += 4) {
    const rgb_f32 out =
        apply_mat3(mat, {img.rgba[i], img.rgba[i + 1], img.rgba[i + 2]});
    img.rgba[i + 0] = out.r;
    img.rgba[i + 1] = out.g;
    img.rgba[i + 2] = out.b;
  }
}

void apply_colour_intensity(linear_image& img,
                            const effect_node& node) noexcept {
  const float sat = param_or(node, "saturation", 100.0F) / 100.0F;
  const float vib = param_or(node, "vibrance", 0.0F) / 100.0F;
  if (std::abs(sat - 1.0F) < 1e-6F && std::abs(vib) < 1e-6F) {
    return;
  }
  for (std::size_t i = 0; i < img.rgba.size(); i += 4) {
    const rgb_f32 px{img.rgba[i], img.rgba[i + 1], img.rgba[i + 2]};
    const float luma = linear_luma(px, img.space);
    // Measure current chroma saturation proxy in [0, 1] so vibrance boosts
    // muted colours more strongly than already-saturated colours.
    const float cmax = std::max({px.r, px.g, px.b, 0.0F});
    const float cmin = std::max(std::min({px.r, px.g, px.b}), 0.0F);
    const float current_sat =
        cmax > 1e-5F ? std::clamp((cmax - cmin) / cmax, 0.0F, 1.0F) : 0.0F;
    const float vib_factor = 1.0F + vib * (1.0F - current_sat);
    const float total_sat = std::max(sat * vib_factor, 0.0F);
    img.rgba[i + 0] = luma + (px.r - luma) * total_sat;
    img.rgba[i + 1] = luma + (px.g - luma) * total_sat;
    img.rgba[i + 2] = luma + (px.b - luma) * total_sat;
  }
}

void apply_curves(linear_image& img, const effect_node& node) noexcept {
  const auto it_luma = node.curves.find("luma");
  const auto it_r = node.curves.find("red");
  const auto it_g = node.curves.find("green");
  const auto it_b = node.curves.find("blue");
  const bool has_luma = it_luma != node.curves.end();
  const bool has_r = it_r != node.curves.end();
  const bool has_g = it_g != node.curves.end();
  const bool has_b = it_b != node.curves.end();
  if (!has_luma && !has_r && !has_g && !has_b) {
    return;
  }
  for (std::size_t i = 0; i < img.rgba.size(); i += 4) {
    rgb_f32 px{img.rgba[i], img.rgba[i + 1], img.rgba[i + 2]};
    if (has_luma) {
      const float y = linear_luma(px, img.space);
      if (y > 1e-6F) {
        const float y_enc = linear_to_encoded(y, img.space);
        const float y_out = encoded_to_linear(eval_curve(it_luma->second, y_enc),
                                              img.space);
        const float ratio = y_out / y;
        px.r *= ratio;
        px.g *= ratio;
        px.b *= ratio;
      }
    }
    if (has_r) {
      px.r = encoded_to_linear(
          eval_curve(it_r->second, linear_to_encoded(px.r, img.space)),
          img.space);
    }
    if (has_g) {
      px.g = encoded_to_linear(
          eval_curve(it_g->second, linear_to_encoded(px.g, img.space)),
          img.space);
    }
    if (has_b) {
      px.b = encoded_to_linear(
          eval_curve(it_b->second, linear_to_encoded(px.b, img.space)),
          img.space);
    }
    img.rgba[i + 0] = px.r;
    img.rgba[i + 1] = px.g;
    img.rgba[i + 2] = px.b;
  }
}

void apply_wheels(linear_image& img, const effect_node& node) noexcept {
  const std::array<float, 3> lift{param_or(node, "lift_r", 0.0F),
                                  param_or(node, "lift_g", 0.0F),
                                  param_or(node, "lift_b", 0.0F)};
  const std::array<float, 3> gamma{param_or(node, "gamma_r", 1.0F),
                                   param_or(node, "gamma_g", 1.0F),
                                   param_or(node, "gamma_b", 1.0F)};
  const std::array<float, 3> gain{param_or(node, "gain_r", 1.0F),
                                  param_or(node, "gain_g", 1.0F),
                                  param_or(node, "gain_b", 1.0F)};
  for (std::size_t i = 0; i < img.rgba.size(); i += 4) {
    for (std::size_t c = 0; c < 3; ++c) {
      // ASC-CDL-inspired lift/gain + gamma in linear light (no hard clamp).
      float v = img.rgba[i + c] * gain[c] + lift[c] * (1.0F - std::min(img.rgba[i + c], 1.0F));
      if (v > 0.0F && std::abs(gamma[c] - 1.0F) > 1e-6F) {
        v = std::pow(v, 1.0F / gamma[c]);
      }
      img.rgba[i + c] = v;
    }
  }
}

void apply_hsl_qualifier(linear_image& img, const effect_node& node) noexcept {
  const float hue_center = param_or(node, "hue_center", 0.0F);
  const float hue_width = param_or(node, "hue_width", 30.0F);
  const float sat_min = param_or(node, "sat_min", 0.0F);
  const float sat_max = param_or(node, "sat_max", 1.0F);
  const float luma_min = param_or(node, "luma_min", 0.0F);
  const float luma_max = param_or(node, "luma_max", 1.0F);
  const float softness = std::max(param_or(node, "softness", 0.15F), 1e-4F);
  const float hue_shift = param_or(node, "hue_shift", 0.0F);
  const float sat_scale = param_or(node, "sat_scale", 1.0F);
  const float luma_shift = param_or(node, "luma_shift", 0.0F);

  for (std::size_t i = 0; i < img.rgba.size(); i += 4) {
    const rgb_f32 enc{linear_to_encoded(img.rgba[i], img.space),
                      linear_to_encoded(img.rgba[i + 1], img.space),
                      linear_to_encoded(img.rgba[i + 2], img.space)};
    const hsl_pixel hsl = rgb_to_hsl(enc);
    float dh = std::abs(hsl.h - hue_center);
    if (dh > 180.0F) {
      dh = 360.0F - dh;
    }
    const float mh = 1.0F - smoothstep(hue_width * 0.5F,
                                       hue_width * 0.5F + softness * 60.0F, dh);
    const float ms = smoothstep(sat_min - softness, sat_min + softness, hsl.s) *
                     (1.0F - smoothstep(sat_max - softness, sat_max + softness,
                                        hsl.s));
    const float ml = smoothstep(luma_min - softness, luma_min + softness, hsl.l) *
                     (1.0F - smoothstep(luma_max - softness,
                                        luma_max + softness, hsl.l));
    const float mask = mh * ms * ml;
    if (mask <= 1e-5F) {
      continue;
    }
    const hsl_pixel graded{
        hsl.h + hue_shift * mask,
        std::clamp(hsl.s * (1.0F + (sat_scale - 1.0F) * mask), 0.0F, 1.0F),
        std::clamp(hsl.l + luma_shift * mask, 0.0F, 1.0F),
    };
    const rgb_f32 graded_enc = hsl_to_rgb(graded);
    img.rgba[i + 0] = encoded_to_linear(graded_enc.r, img.space);
    img.rgba[i + 1] = encoded_to_linear(graded_enc.g, img.space);
    img.rgba[i + 2] = encoded_to_linear(graded_enc.b, img.space);
  }
}

void apply_vignette(linear_image& img, const effect_node& node) noexcept {
  const float amount = param_or(node, "amount", 0.0F);
  if (std::abs(amount) < 1e-6F) {
    return;
  }
  const float midpoint = param_or(node, "midpoint", 50.0F) / 100.0F;
  const float roundness = param_or(node, "roundness", 0.0F) / 100.0F;
  const float feather = std::max(param_or(node, "feather", 50.0F) / 100.0F, 0.05F);
  const float aspect =
      img.height > 0
          ? static_cast<float>(img.width) / static_cast<float>(img.height)
          : 1.0F;
  const float ax = 1.0F + (aspect - 1.0F) * std::max(roundness, 0.0F);
  for (std::uint32_t y = 0; y < img.height; ++y) {
    const float ny =
        ((static_cast<float>(y) + 0.5F) / static_cast<float>(img.height)) * 2.0F -
        1.0F;
    for (std::uint32_t x = 0; x < img.width; ++x) {
      const float nx =
          (((static_cast<float>(x) + 0.5F) / static_cast<float>(img.width)) *
               2.0F -
           1.0F) *
          ax;
      const float dist = std::sqrt(nx * nx + ny * ny);
      const float falloff =
          smoothstep(midpoint * 0.8F, midpoint * 0.8F + feather * 0.9F, dist);
      const float gain = std::exp2(amount * 0.45F * falloff);
      const std::size_t idx =
          (static_cast<std::size_t>(y) * img.width + x) * 4U;
      img.rgba[idx + 0] *= gain;
      img.rgba[idx + 1] *= gain;
      img.rgba[idx + 2] *= gain;
    }
  }
}

void apply_grain(linear_image& img, const effect_node& node) noexcept {
  const float amount = param_or(node, "amount", 0.0F) / 100.0F;
  if (amount <= 1e-6F) {
    return;
  }
  const float size = std::max(param_or(node, "size", 1.0F), 0.5F);
  const auto seed = static_cast<std::uint64_t>(
      std::max(param_or(node, "seed", 1.0F), 0.0F));
  for (std::uint32_t y = 0; y < img.height; ++y) {
    const auto gy = static_cast<std::uint32_t>(static_cast<float>(y) / size);
    for (std::uint32_t x = 0; x < img.width; ++x) {
      const auto gx = static_cast<std::uint32_t>(static_cast<float>(x) / size);
      const float n = deterministic_grain_noise(gx, gy, seed);
      const std::size_t idx =
          (static_cast<std::size_t>(y) * img.width + x) * 4U;
      const float y_luma =
          std::clamp(linear_luma({img.rgba[idx], img.rgba[idx + 1],
                                  img.rgba[idx + 2]},
                                 img.space),
                     0.0F, 1.0F);
      // Midtone-weighted film grain envelope: peaks around middle grey.
      const float weight = 4.0F * y_luma * (1.0F - y_luma) + 0.15F;
      const float delta = n * amount * 0.06F * weight;
      img.rgba[idx + 0] += delta;
      img.rgba[idx + 1] += delta;
      img.rgba[idx + 2] += delta;
    }
  }
}

void apply_sharpen(linear_image& img, const effect_node& node) {
  const float amount = param_or(node, "amount", 0.0F) / 100.0F;
  if (amount <= 1e-6F || img.width < 3 || img.height < 3) {
    return;
  }
  // Documented 3x3 Gaussian blur kernel [1 2 1; 2 4 2; 1 2 1] / 16 for
  // linear-light unsharp mask: out = orig + strength * (orig - blur).
  const float strength = amount * 1.25F;
  const std::vector<float> src = img.rgba;
  for (std::uint32_t y = 0; y < img.height; ++y) {
    const std::uint32_t ym = y > 0 ? y - 1 : 0;
    const std::uint32_t yp = y + 1 < img.height ? y + 1 : img.height - 1;
    for (std::uint32_t x = 0; x < img.width; ++x) {
      const std::uint32_t xm = x > 0 ? x - 1 : 0;
      const std::uint32_t xp = x + 1 < img.width ? x + 1 : img.width - 1;
      const std::size_t dst_idx =
          (static_cast<std::size_t>(y) * img.width + x) * 4U;
      for (std::size_t c = 0; c < 3; ++c) {
        auto at = [&](std::uint32_t px, std::uint32_t py) -> float {
          return src[(static_cast<std::size_t>(py) * img.width + px) * 4U + c];
        };
        const float blur =
            (at(xm, ym) + 2.0F * at(x, ym) + at(xp, ym) + 2.0F * at(xm, y) +
             4.0F * at(x, y) + 2.0F * at(xp, y) + at(xm, yp) +
             2.0F * at(x, yp) + at(xp, yp)) /
            16.0F;
        const float orig = at(x, y);
        img.rgba[dst_idx + c] = orig + strength * (orig - blur);
      }
    }
  }
}

const qcore::image::layer* find_first_raster_layer(
    const std::vector<qcore::image::layer>& layers) noexcept {
  for (const qcore::image::layer& entry : layers) {
    if (entry.kind == qcore::image::layer_kind::raster &&
        !entry.pixels.empty() && entry.width > 0 && entry.height > 0) {
      return &entry;
    }
    if (!entry.children.empty()) {
      const qcore::image::layer* child = find_first_raster_layer(entry.children);
      if (child != nullptr) {
        return child;
      }
    }
  }
  return nullptr;
}

}  // namespace

bool linear_image::valid() const noexcept {
  if (width == 0 || height == 0) {
    return false;
  }
  const std::size_t expected =
      static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U;
  return rgba.size() == expected;
}

qcore::result<linear_image> linear_image_from_document(
    const qcore::image::image_document& doc, working_space space) {
  if (doc.width == 0 || doc.height == 0) {
    return qcore::result<linear_image>::err(errors::make_error(
        errors::kInvalidImage, "image_document has zero dimensions"));
  }
  const qcore::image::layer* src = find_first_raster_layer(doc.layers);
  if (src == nullptr) {
    return qcore::result<linear_image>::err(errors::make_error(
        errors::kInvalidImage,
        "image_document contains no populated raster layer"));
  }

  linear_image img;
  img.width = src->width;
  img.height = src->height;
  img.space = space;
  const std::size_t pixel_count =
      static_cast<std::size_t>(src->width) * static_cast<std::size_t>(src->height);
  img.rgba.resize(pixel_count * 4U, 1.0F);

  const std::size_t ch = std::max<std::size_t>(src->channel_count, 1U);
  const std::size_t bps = qcore::image::bytes_per_sample(doc.depth);
  const std::size_t required_bytes = pixel_count * ch * bps;
  if (src->pixels.size() < required_bytes) {
    return qcore::result<linear_image>::err(errors::make_error(
        errors::kInvalidImage,
        "raster layer pixel buffer smaller than width * height * channels * "
        "bytes_per_sample"));
  }

  for (std::size_t p = 0; p < pixel_count; ++p) {
    std::array<float, 4> vals{0.0F, 0.0F, 0.0F, 1.0F};
    for (std::size_t c = 0; c < std::min<std::size_t>(ch, 4U); ++c) {
      const std::size_t off = (p * ch + c) * bps;
      if (doc.depth == qcore::image::bit_depth::bits8) {
        vals[c] = static_cast<float>(src->pixels[off]) / 255.0F;
      } else if (doc.depth == qcore::image::bit_depth::bits16) {
        const std::uint16_t raw = static_cast<std::uint16_t>(
            (static_cast<std::uint16_t>(src->pixels[off]) << 8U) |
            static_cast<std::uint16_t>(src->pixels[off + 1]));
        vals[c] = static_cast<float>(raw) / 65535.0F;
      } else {
        float f = 0.0F;
        std::memcpy(&f, &src->pixels[off], sizeof(float));
        vals[c] = f;
      }
    }
    if (ch == 1 || ch == 2) {
      vals[1] = vals[0];
      vals[2] = vals[0];
      if (ch == 2) {
        vals[3] = vals[1];
      }
    }
    const bool is_float = (doc.depth == qcore::image::bit_depth::bits32);
    img.rgba[p * 4U + 0] =
        is_float ? vals[0] : encoded_to_linear(vals[0], space);
    img.rgba[p * 4U + 1] =
        is_float ? vals[1] : encoded_to_linear(vals[1], space);
    img.rgba[p * 4U + 2] =
        is_float ? vals[2] : encoded_to_linear(vals[2], space);
    img.rgba[p * 4U + 3] = vals[3];
  }
  return qcore::result<linear_image>::ok(std::move(img));
}

qcore::result<linear_image> evaluate_preset(const linear_image& input,
                                            const preset& p) {
  if (!input.valid()) {
    return qcore::result<linear_image>::err(errors::make_error(
        errors::kInvalidImage, "input linear_image has invalid dimensions"));
  }
  const auto valid = validate_preset(p);
  if (!valid.has_value()) {
    return qcore::result<linear_image>::err(valid.error());
  }

  linear_image current = input;
  current.space = p.space;

  for (const effect_node& node : p.effects) {
    if (!node.enabled) {
      continue;
    }
    if (node.id == "exposure") {
      apply_exposure(current, node);
    } else if (node.id == "contrast") {
      apply_contrast(current, node);
    } else if (node.id == "tone_range") {
      apply_tone_range(current, node);
    } else if (node.id == "white_balance") {
      apply_white_balance(current, node);
    } else if (node.id == "colour_intensity") {
      apply_colour_intensity(current, node);
    } else if (node.id == "curves") {
      apply_curves(current, node);
    } else if (node.id == "wheels") {
      apply_wheels(current, node);
    } else if (node.id == "hsl_qualifier") {
      apply_hsl_qualifier(current, node);
    } else if (node.id == "vignette") {
      apply_vignette(current, node);
    } else if (node.id == "grain") {
      apply_grain(current, node);
    } else if (node.id == "sharpen") {
      apply_sharpen(current, node);
    } else {
      return qcore::result<linear_image>::err(errors::make_error(
          errors::kUnknownEffect, "unknown effect id: " + node.id));
    }
  }
  return qcore::result<linear_image>::ok(std::move(current));
}

}  // namespace qcore::color
