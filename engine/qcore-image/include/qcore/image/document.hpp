// qcore::image::document — layered engine document model with strict
// byte-for-byte preservation of unrepresented format data (ORDER 56).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/result.hpp"

namespace qcore::image {

enum class color_mode : std::uint8_t {
  rgb = 0,
  grayscale = 1,
  cmyk = 2,
  lab = 3,
};

enum class bit_depth : std::uint8_t {
  bits8 = 8,
  bits16 = 16,
  bits32 = 32,
};

enum class layer_kind : std::uint8_t {
  raster = 0,
  group = 1,
  text = 2,
  adjustment = 3,
};

enum class blend_mode : std::uint8_t {
  normal = 0,
  multiply = 1,
  screen = 2,
  overlay = 3,
  darken = 4,
  lighten = 5,
  color_dodge = 6,
  color_burn = 7,
  hard_light = 8,
  soft_light = 9,
  difference = 10,
  exclusion = 11,
  hue = 12,
  saturation = 13,
  color = 14,
  luminosity = 15,
  pass_through = 16,
};

enum class format_id : std::uint8_t {
  unknown = 0,
  png = 1,
  jpeg = 2,
  psd = 3,
  psb = 4,
  tiff = 5,
  ora = 6,
  pdn = 7,
  kra = 8,
  xcf = 9,
  svg = 10,
  pdf = 11,
  eps = 12,
  ai = 13,
  indd = 14,
  raw_dng = 15,
  raw_cr2 = 16,
  raw_nef = 17,
  raw_arw = 18,
  webp = 19,
};

// Verbatim byte-for-byte preservation slot for any format block, tag,
// resource, or element that the engine cannot represent natively.
struct preserved_block {
  std::string tag;
  std::string scope;
  std::vector<std::uint8_t> bytes;

  bool operator==(const preserved_block& other) const = default;
};

struct layer_mask {
  std::int32_t x = 0;
  std::int32_t y = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint8_t default_value = 255;
  bool enabled = true;
  bool inverted = false;
  std::vector<std::uint8_t> pixels;

  bool operator==(const layer_mask& other) const = default;
};

struct text_layer_data {
  std::string text;
  std::string font_family;
  float font_size = 12.0F;
  std::array<std::uint8_t, 4> rgba = {0, 0, 0, 255};
  std::vector<std::uint8_t> raw_engine_data;

  bool operator==(const text_layer_data& other) const = default;
};

struct adjustment_layer_data {
  std::string kind;
  std::vector<std::uint8_t> payload;

  bool operator==(const adjustment_layer_data& other) const = default;
};

struct layer_effect {
  std::string kind;
  bool enabled = true;
  std::vector<std::uint8_t> payload;

  bool operator==(const layer_effect& other) const = default;
};

struct layer {
  std::uint64_t id = 0;
  layer_kind kind = layer_kind::raster;
  std::string name;
  bool visible = true;
  std::uint8_t opacity = 255;
  blend_mode blend = blend_mode::normal;
  std::int32_t x = 0;
  std::int32_t y = 0;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t channel_count = 4;
  std::vector<std::uint8_t> pixels;
  std::optional<layer_mask> mask;
  std::optional<text_layer_data> text;
  std::optional<adjustment_layer_data> adjustment;
  std::vector<layer_effect> effects;
  std::vector<layer> children;
  std::vector<preserved_block> preserved_blocks;

  bool operator==(const layer& other) const = default;
};

struct image_document {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  color_mode mode = color_mode::rgb;
  bit_depth depth = bit_depth::bits8;
  format_id source_format = format_id::unknown;
  bool read_only = false;
  std::string read_only_warning;
  bool modified = false;
  std::vector<std::uint8_t> icc_profile;
  std::vector<std::uint8_t> exif_data;
  std::vector<std::uint8_t> original_bytes;
  std::vector<layer> layers;
  std::vector<preserved_block> preserved_blocks;

  void mark_read_only(std::string warning);
  void add_preserved_block(preserved_block block);
  [[nodiscard]] std::size_t total_layer_count() const;
  [[nodiscard]] layer* find_layer_by_name(std::string_view name);
  [[nodiscard]] const layer* find_layer_by_name(std::string_view name) const;
};

[[nodiscard]] std::uint32_t base_channel_count(color_mode mode);
[[nodiscard]] std::uint32_t channel_count_for(color_mode mode, bool has_alpha);
[[nodiscard]] std::size_t bytes_per_sample(bit_depth depth);
[[nodiscard]] std::string_view format_name(format_id id);
[[nodiscard]] qcore::result<void> validate_document(const image_document& doc);

}  // namespace qcore::image
