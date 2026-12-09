// qcore::image::psd — PSD (v1) and PSB (v2) layered read/write implementation
// covering Phases A (raster/groups/order/names/visibility/opacity/blend/masks),
// B (text & adjustment layers), and C (layer effects) with verbatim preservation
// of all unrepresented blocks.
//
// Apache-2.0 ported/adapted into C++20 from pinned commit
// 45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a (see
// engine/qcore-image/third_party/LICENSE-APACHE, NOTICE, ATTRIBUTION.md).
// Modified for qcore::image::image_document.
#include "qcore/image/psd.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "detail/parse_number.hpp"
#include "detail/zlib_util.hpp"
#include "qcore/error.hpp"
#include "qcore/image/format_errors.hpp"

namespace qcore::image {

namespace {

std::uint16_t rd_be16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8U) |
                                    static_cast<std::uint16_t>(p[1]));
}

std::uint32_t rd_be32(const std::uint8_t* p) {
  return (static_cast<std::uint32_t>(p[0]) << 24U) |
         (static_cast<std::uint32_t>(p[1]) << 16U) |
         (static_cast<std::uint32_t>(p[2]) << 8U) |
         static_cast<std::uint32_t>(p[3]);
}

std::int32_t rd_be32s(const std::uint8_t* p) {
  return static_cast<std::int32_t>(rd_be32(p));
}

std::uint64_t rd_be64(const std::uint8_t* p) {
  return (static_cast<std::uint64_t>(rd_be32(p)) << 32U) |
         static_cast<std::uint64_t>(rd_be32(p + 4U));
}

void wr_be16(std::vector<std::uint8_t>& out, std::uint16_t v) {
  out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
}

void wr_be32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
}

void wr_be64(std::vector<std::uint8_t>& out, std::uint64_t v) {
  wr_be32(out, static_cast<std::uint32_t>((v >> 32U) & 0xFFFFFFFFU));
  wr_be32(out, static_cast<std::uint32_t>(v & 0xFFFFFFFFU));
}

void wr_len(std::vector<std::uint8_t>& out, std::uint64_t v, bool is_psb) {
  if (is_psb) {
    wr_be64(out, v);
  } else {
    wr_be32(out, static_cast<std::uint32_t>(v));
  }
}

bool is_psb_long_block_key(std::string_view key) {
  static constexpr std::array<std::string_view, 12> kLongKeys = {
      "LMsk", "Lr16", "Lr32", "Layr", "Mt16", "Mt32",
      "Mtrn", "Alph", "FMsk", "lnk2", "FEid", "FXid"};
  return std::find(kLongKeys.begin(), kLongKeys.end(), key) != kLongKeys.end();
}

bool is_adjustment_key(std::string_view key) {
  static constexpr std::array<std::string_view, 19> kAdjKeys = {
      "levl", "curv", "brit", "hue2", "nvrt", "thrs", "post",
      "vibA", "expA", "blnc", "blwh", "phfl", "mixr", "clrL",
      "selc", "grdm", "SoCo", "GdFl", "PtFl"};
  return std::find(kAdjKeys.begin(), kAdjKeys.end(), key) != kAdjKeys.end();
}

std::array<char, 4> blend_to_psd_key(blend_mode m) {
  switch (m) {
    case blend_mode::normal:
      return {'n', 'o', 'r', 'm'};
    case blend_mode::multiply:
      return {'m', 'u', 'l', ' '};
    case blend_mode::screen:
      return {'s', 'c', 'r', 'n'};
    case blend_mode::overlay:
      return {'o', 'v', 'e', 'r'};
    case blend_mode::darken:
      return {'d', 'a', 'r', 'k'};
    case blend_mode::lighten:
      return {'l', 'i', 't', 'e'};
    case blend_mode::color_dodge:
      return {'d', 'i', 'v', ' '};
    case blend_mode::color_burn:
      return {'i', 'd', 'i', 'v'};
    case blend_mode::hard_light:
      return {'h', 'L', 'i', 't'};
    case blend_mode::soft_light:
      return {'s', 'L', 'i', 't'};
    case blend_mode::difference:
      return {'d', 'i', 'f', 'f'};
    case blend_mode::exclusion:
      return {'s', 'm', 'u', 'd'};
    case blend_mode::hue:
      return {'h', 'u', 'e', ' '};
    case blend_mode::saturation:
      return {'s', 'a', 't', ' '};
    case blend_mode::color:
      return {'c', 'o', 'l', 'r'};
    case blend_mode::luminosity:
      return {'l', 'u', 'm', ' '};
    case blend_mode::pass_through:
      return {'p', 'a', 's', 's'};
  }
  return {'n', 'o', 'r', 'm'};
}

blend_mode psd_key_to_blend(std::string_view key) {
  if (key == "mul ") return blend_mode::multiply;
  if (key == "scrn") return blend_mode::screen;
  if (key == "over") return blend_mode::overlay;
  if (key == "dark") return blend_mode::darken;
  if (key == "lite") return blend_mode::lighten;
  if (key == "div ") return blend_mode::color_dodge;
  if (key == "idiv") return blend_mode::color_burn;
  if (key == "hLit") return blend_mode::hard_light;
  if (key == "sLit") return blend_mode::soft_light;
  if (key == "diff") return blend_mode::difference;
  if (key == "smud") return blend_mode::exclusion;
  if (key == "hue ") return blend_mode::hue;
  if (key == "sat ") return blend_mode::saturation;
  if (key == "colr") return blend_mode::color;
  if (key == "lum ") return blend_mode::luminosity;
  if (key == "pass") return blend_mode::pass_through;
  return blend_mode::normal;
}

std::uint16_t color_mode_to_psd(color_mode m) {
  switch (m) {
    case color_mode::grayscale:
      return 1U;
    case color_mode::rgb:
      return 3U;
    case color_mode::cmyk:
      return 4U;
    case color_mode::lab:
      return 9U;
  }
  return 3U;
}

qcore::result<color_mode> psd_to_color_mode(std::uint16_t m) {
  switch (m) {
    case 1U:
      return qcore::result<color_mode>::ok(color_mode::grayscale);
    case 3U:
      return qcore::result<color_mode>::ok(color_mode::rgb);
    case 4U:
      return qcore::result<color_mode>::ok(color_mode::cmyk);
    case 9U:
      return qcore::result<color_mode>::ok(color_mode::lab);
    default:
      return qcore::result<color_mode>::err(qcore::make_error(
          errors::kUnsupportedFeature, "unsupported PSD color mode", "image"));
  }
}

qcore::result<std::vector<std::uint8_t>> decode_packbits(
    std::span<const std::uint8_t> src,
    std::size_t expected_len) {
  std::vector<std::uint8_t> out;
  out.reserve(expected_len);
  std::size_t pos = 0;
  while (pos < src.size() && out.size() < expected_len) {
    const auto n = static_cast<std::int8_t>(src[pos++]);
    if (n >= 0) {
      const std::size_t cnt = static_cast<std::size_t>(n) + 1U;
      if (pos + cnt > src.size()) {
        return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
            errors::kBadFormat, "truncated PackBits literal run", "image"));
      }
      out.insert(out.end(), src.begin() + static_cast<std::ptrdiff_t>(pos),
                 src.begin() + static_cast<std::ptrdiff_t>(pos + cnt));
      pos += cnt;
    } else if (n != -128) {
      const std::size_t cnt = static_cast<std::size_t>(1 - static_cast<int>(n));
      if (pos >= src.size()) {
        return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
            errors::kBadFormat, "truncated PackBits repeat run", "image"));
      }
      const std::uint8_t val = src[pos++];
      out.insert(out.end(), cnt, val);
    }
  }
  out.resize(expected_len, 0U);
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
}

std::uint32_t host_float_to_be32(float f) {
  std::uint32_t bits = 0U;
  std::memcpy(&bits, &f, sizeof(float));
  return bits;
}

float be32_to_host_float(const std::uint8_t* p) {
  const std::uint32_t bits = rd_be32(p);
  float f = 0.0F;
  std::memcpy(&f, &bits, sizeof(float));
  return f;
}

void convert_plane_be32_to_host_float(std::vector<std::uint8_t>& plane) {
  const std::size_t count = plane.size() / sizeof(float);
  for (std::size_t i = 0; i < count; ++i) {
    const float f = be32_to_host_float(plane.data() + i * sizeof(float));
    std::memcpy(plane.data() + i * sizeof(float), &f, sizeof(float));
  }
}

void convert_plane_host_float_to_be32(std::span<const std::uint8_t> src,
                                      std::uint8_t* dst) {
  const std::size_t count = src.size() / sizeof(float);
  for (std::size_t i = 0; i < count; ++i) {
    float f = 0.0F;
    std::memcpy(&f, src.data() + i * sizeof(float), sizeof(float));
    const std::uint32_t bits = host_float_to_be32(f);
    dst[i * 4U + 0U] = static_cast<std::uint8_t>((bits >> 24U) & 0xFFU);
    dst[i * 4U + 1U] = static_cast<std::uint8_t>((bits >> 16U) & 0xFFU);
    dst[i * 4U + 2U] = static_cast<std::uint8_t>((bits >> 8U) & 0xFFU);
    dst[i * 4U + 3U] = static_cast<std::uint8_t>(bits & 0xFFU);
  }
}

struct channel_decode_spec {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::size_t sample_bytes = 1;
  bool is_psb = false;
};

qcore::result<std::vector<std::uint8_t>> decode_channel_data(
    std::span<const std::uint8_t> data,
    channel_decode_spec spec) {
  const std::size_t row_bytes =
      static_cast<std::size_t>(spec.width) * spec.sample_bytes;
  const std::size_t total_bytes =
      row_bytes * static_cast<std::size_t>(spec.height);
  if (total_bytes == 0U) {
    return qcore::result<std::vector<std::uint8_t>>::ok({});
  }
  if (data.size() < 2U) {
    return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
        errors::kBadFormat, "truncated PSD channel data", "image"));
  }
  const std::uint16_t comp = rd_be16(data.data());
  const auto payload = data.subspan(2U);
  std::vector<std::uint8_t> out;
  if (comp == 0U) {
    if (payload.size() < total_bytes) {
      return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
          errors::kBadFormat, "truncated raw PSD channel", "image"));
    }
    out.assign(payload.begin(),
               payload.begin() + static_cast<std::ptrdiff_t>(total_bytes));
  } else if (comp == 1U) {
    const std::size_t count_bytes = spec.is_psb ? 4U : 2U;
    const std::size_t table_size =
        static_cast<std::size_t>(spec.height) * count_bytes;
    if (payload.size() < table_size) {
      return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
          errors::kBadFormat, "truncated RLE row count table", "image"));
    }
    out.reserve(total_bytes);
    std::size_t rle_off = table_size;
    for (std::uint32_t y = 0; y < spec.height; ++y) {
      const std::size_t row_len =
          spec.is_psb ? rd_be32(payload.data() + static_cast<std::size_t>(y) * 4U)
                      : rd_be16(payload.data() + static_cast<std::size_t>(y) * 2U);
      if (rle_off + row_len > payload.size()) {
        return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
            errors::kBadFormat, "truncated RLE scanline", "image"));
      }
      auto row = decode_packbits(payload.subspan(rle_off, row_len), row_bytes);
      if (!row.has_value()) {
        return row;
      }
      const auto r = std::move(row).take_value();
      out.insert(out.end(), r.begin(), r.end());
      rle_off += row_len;
    }
  } else if (comp == 2U || comp == 3U) {
    auto inflated = detail::zlib_decompress(payload, total_bytes + 64U);
    if (!inflated.has_value()) {
      return inflated;
    }
    out = std::move(inflated).take_value();
    if (out.size() < total_bytes) {
      return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
          errors::kBadFormat, "truncated ZIP PSD channel", "image"));
    }
    out.resize(total_bytes);
    if (comp == 3U) {
      // Horizontal differencing prediction decode (8-bit, 16-bit, and 32-bit
      // float planar byte-interleaved delta per Adobe PSD specification).
      for (std::uint32_t y = 0; y < spec.height; ++y) {
        std::uint8_t* row = out.data() + static_cast<std::size_t>(y) * row_bytes;
        if (spec.sample_bytes == 1U) {
          for (std::size_t x = 1U; x < row_bytes; ++x) {
            row[x] = static_cast<std::uint8_t>((row[x] + row[x - 1U]) & 0xFFU);
          }
        } else if (spec.sample_bytes == 2U) {
          for (std::uint32_t x = 1U; x < spec.width; ++x) {
            const std::size_t sx = static_cast<std::size_t>(x);
            const std::uint16_t prev = rd_be16(row + (sx - 1U) * 2U);
            const std::uint16_t cur = rd_be16(row + sx * 2U);
            const auto sum = static_cast<std::uint16_t>(prev + cur);
            row[sx * 2U] = static_cast<std::uint8_t>((sum >> 8U) & 0xFFU);
            row[sx * 2U + 1U] = static_cast<std::uint8_t>(sum & 0xFFU);
          }
        } else if (spec.sample_bytes == 4U) {
          for (std::size_t x = 1U; x < row_bytes; ++x) {
            row[x] = static_cast<std::uint8_t>((row[x] + row[x - 1U]) & 0xFFU);
          }
          std::vector<std::uint8_t> reordered(row_bytes);
          const std::size_t w = static_cast<std::size_t>(spec.width);
          for (std::size_t x = 0; x < w; ++x) {
            reordered[x * 4U + 0U] = row[x];
            reordered[x * 4U + 1U] = row[w + x];
            reordered[x * 4U + 2U] = row[2U * w + x];
            reordered[x * 4U + 3U] = row[3U * w + x];
          }
          std::memcpy(row, reordered.data(), row_bytes);
        }
      }
    }
  } else {
    return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
        errors::kUnsupportedFeature, "unsupported PSD channel compression",
        "image"));
  }
  if (spec.sample_bytes == 4U) {
    convert_plane_be32_to_host_float(out);
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
}

void write_tagged_block(std::vector<std::uint8_t>& out,
                        std::string_view key,
                        std::span<const std::uint8_t> data,
                        bool is_psb) {
  out.push_back('8');
  out.push_back('B');
  out.push_back('I');
  out.push_back('M');
  for (std::size_t i = 0; i < 4U; ++i) {
    out.push_back(i < key.size() ? static_cast<std::uint8_t>(key[i]) : ' ');
  }
  const bool long_len = is_psb && is_psb_long_block_key(key);
  wr_len(out, data.size(), long_len);
  out.insert(out.end(), data.begin(), data.end());
  if ((data.size() & 1U) != 0U) {
    out.push_back(0U);
  }
}

void write_unicode_string(std::vector<std::uint8_t>& out,
                          std::string_view utf8) {
  wr_be32(out, static_cast<std::uint32_t>(utf8.size()));
  for (const char ch : utf8) {
    wr_be16(out, static_cast<std::uint16_t>(static_cast<std::uint8_t>(ch)));
  }
}

std::string read_unicode_string(std::span<const std::uint8_t> data) {
  if (data.size() < 4U) {
    return {};
  }
  const std::uint32_t count = rd_be32(data.data());
  std::string out;
  out.reserve(count);
  for (std::size_t i = 0; i < count && 4U + i * 2U + 2U <= data.size(); ++i) {
    const std::uint16_t u16 = rd_be16(data.data() + 4U + i * 2U);
    if (u16 == 0U) {
      break;
    }
    if (u16 < 0x80U) {
      out.push_back(static_cast<char>(u16));
    } else {
      out.push_back('?');
    }
  }
  return out;
}

struct flat_layer_record {
  layer item;
  int lsct_type = 0;  // 0=normal, 1/2=group open/closed, 3=group end divider
};

void flatten_layers_for_psd(const std::vector<layer>& tree,
                            std::vector<flat_layer_record>& out) {
  // PSD stores layers bottom-to-top; a group's bounding divider (lsct=3)
  // comes first, then children, then the group header (lsct=1).
  for (const auto& item : tree) {
    if (item.kind == layer_kind::group) {
      flat_layer_record end_div;
      end_div.item.name = "</Layer group>";
      end_div.lsct_type = 3;
      out.push_back(std::move(end_div));
      flatten_layers_for_psd(item.children, out);
      flat_layer_record hdr;
      hdr.item = item;
      hdr.item.children.clear();
      hdr.lsct_type = 1;
      out.push_back(std::move(hdr));
    } else {
      flat_layer_record rec;
      rec.item = item;
      rec.lsct_type = 0;
      out.push_back(std::move(rec));
    }
  }
}

std::vector<layer> unflatten_layers_from_psd(
    std::vector<flat_layer_record>& flat) {
  // Walk top-to-bottom (reverse of PSD bottom-to-top order):
  // lsct 1/2 opens a group; lsct 3 closes it.
  std::vector<layer> root;
  std::vector<layer> group_stack;
  for (auto it = flat.rbegin(); it != flat.rend(); ++it) {
    if (it->lsct_type == 1 || it->lsct_type == 2) {
      layer grp = std::move(it->item);
      grp.kind = layer_kind::group;
      group_stack.push_back(std::move(grp));
    } else if (it->lsct_type == 3) {
      if (!group_stack.empty()) {
        layer finished = std::move(group_stack.back());
        group_stack.pop_back();
        // Reverse children back to bottom-to-top storage order.
        std::reverse(finished.children.begin(), finished.children.end());
        if (group_stack.empty()) {
          root.push_back(std::move(finished));
        } else {
          group_stack.back().children.push_back(std::move(finished));
        }
      }
    } else {
      if (group_stack.empty()) {
        root.push_back(std::move(it->item));
      } else {
        group_stack.back().children.push_back(std::move(it->item));
      }
    }
  }
  while (!group_stack.empty()) {
    layer unfinished = std::move(group_stack.back());
    group_stack.pop_back();
    std::reverse(unfinished.children.begin(), unfinished.children.end());
    root.push_back(std::move(unfinished));
  }
  std::reverse(root.begin(), root.end());
  return root;
}

}  // namespace

qcore::result<std::vector<layer>> decode_psd_layer_block(
    std::span<const std::uint8_t> data,
    bool is_psb,
    bit_depth depth,
    color_mode mode) {
  if (data.size() < 2U) {
    return qcore::result<std::vector<layer>>::ok({});
  }
  std::size_t pos = 0;
  const auto raw_count = static_cast<std::int16_t>(rd_be16(data.data()));
  pos += 2U;
  const std::size_t layer_count =
      static_cast<std::size_t>(raw_count < 0 ? -raw_count : raw_count);

  struct raw_channel_ref {
    std::int16_t id = 0;
    std::uint64_t length = 0;
  };
  struct parsed_rec {
    flat_layer_record rec;
    std::vector<raw_channel_ref> channels;
  };

  std::vector<parsed_rec> records;
  records.reserve(layer_count);
  const std::uint32_t base_ch = base_channel_count(mode);
  const std::size_t sample_bytes = bytes_per_sample(depth);

  for (std::size_t i = 0; i < layer_count; ++i) {
    if (pos + 18U > data.size()) {
      return qcore::result<std::vector<layer>>::err(qcore::make_error(
          errors::kBadFormat, "truncated PSD layer record header", "image"));
    }
    const std::int32_t top = rd_be32s(data.data() + pos);
    const std::int32_t left = rd_be32s(data.data() + pos + 4U);
    const std::int32_t bottom = rd_be32s(data.data() + pos + 8U);
    const std::int32_t right = rd_be32s(data.data() + pos + 12U);
    const std::uint16_t ch_count = rd_be16(data.data() + pos + 16U);
    pos += 18U;

    parsed_rec pr;
    pr.rec.item.id = static_cast<std::uint64_t>(i + 1U);
    pr.rec.item.x = left;
    pr.rec.item.y = top;
    pr.rec.item.width =
        (right > left) ? static_cast<std::uint32_t>(right - left) : 0U;
    pr.rec.item.height =
        (bottom > top) ? static_cast<std::uint32_t>(bottom - top) : 0U;

    const std::size_t ch_entry_size = is_psb ? 10U : 6U;
    if (pos + static_cast<std::size_t>(ch_count) * ch_entry_size + 16U >
        data.size()) {
      return qcore::result<std::vector<layer>>::err(qcore::make_error(
          errors::kBadFormat, "truncated PSD channel info table", "image"));
    }
    for (std::uint16_t c = 0; c < ch_count; ++c) {
      raw_channel_ref cr;
      cr.id = static_cast<std::int16_t>(rd_be16(data.data() + pos));
      pos += 2U;
      cr.length = is_psb ? rd_be64(data.data() + pos)
                         : rd_be32(data.data() + pos);
      pos += is_psb ? 8U : 4U;
      pr.channels.push_back(cr);
    }

    if (std::memcmp(data.data() + pos, "8BIM", 4U) != 0) {
      return qcore::result<std::vector<layer>>::err(qcore::make_error(
          errors::kBadFormat, "invalid PSD blend signature", "image"));
    }
    pos += 4U;
    const std::string_view blend_key(
        reinterpret_cast<const char*>(data.data() + pos), 4U);
    pr.rec.item.blend = psd_key_to_blend(blend_key);
    pos += 4U;
    pr.rec.item.opacity = data[pos++];
    ++pos;  // clipping
    const std::uint8_t flags = data[pos++];
    pr.rec.item.visible = ((flags & 0x02U) == 0U);
    ++pos;  // filler
    const std::uint32_t extra_len = rd_be32(data.data() + pos);
    pos += 4U;
    if (pos + extra_len > data.size()) {
      return qcore::result<std::vector<layer>>::err(qcore::make_error(
          errors::kBadFormat, "truncated PSD layer extra data", "image"));
    }
    const std::size_t extra_end = pos + extra_len;

    // 1. Layer mask data
    if (pos + 4U <= extra_end) {
      const std::uint32_t mask_len = rd_be32(data.data() + pos);
      pos += 4U;
      if (mask_len >= 20U && pos + mask_len <= extra_end) {
        const std::int32_t mt = rd_be32s(data.data() + pos);
        const std::int32_t ml = rd_be32s(data.data() + pos + 4U);
        const std::int32_t mb = rd_be32s(data.data() + pos + 8U);
        const std::int32_t mr = rd_be32s(data.data() + pos + 12U);
        const std::uint8_t def_val = data[pos + 16U];
        const std::uint8_t mflags = data[pos + 17U];
        layer_mask m;
        m.x = ml;
        m.y = mt;
        m.width = (mr > ml) ? static_cast<std::uint32_t>(mr - ml) : 0U;
        m.height = (mb > mt) ? static_cast<std::uint32_t>(mb - mt) : 0U;
        m.default_value = def_val;
        m.enabled = ((mflags & 0x02U) == 0U);
        m.inverted = ((mflags & 0x04U) != 0U);
        pr.rec.item.mask = std::move(m);
      }
      pos += std::min<std::size_t>(mask_len, extra_end - pos);
    }

    // 2. Blending ranges
    if (pos + 4U <= extra_end) {
      const std::uint32_t br_len = rd_be32(data.data() + pos);
      pos += 4U;
      pos += std::min<std::size_t>(br_len, extra_end - pos);
    }

    // 3. Pascal layer name (padded to 4-byte boundary)
    if (pos < extra_end) {
      const std::uint8_t nlen = data[pos++];
      const std::size_t avail = std::min<std::size_t>(nlen, extra_end - pos);
      pr.rec.item.name.assign(
          reinterpret_cast<const char*>(data.data() + pos), avail);
      pos += avail;
      const std::size_t padded = ((1U + nlen + 3U) & ~std::size_t{3U}) - (1U + avail);
      pos += std::min<std::size_t>(padded, extra_end - pos);
    }

    // 4. Additional tagged layer blocks (luni, lsct, TySh, adjustments, lfx2,
    //    and any unknown block preserved verbatim!)
    while (pos + 12U <= extra_end) {
      const bool sig_ok = (std::memcmp(data.data() + pos, "8BIM", 4U) == 0 ||
                           std::memcmp(data.data() + pos, "8B64", 4U) == 0);
      if (!sig_ok) {
        break;
      }
      pos += 4U;
      const std::string key(reinterpret_cast<const char*>(data.data() + pos), 4U);
      pos += 4U;
      const bool long_len = is_psb && is_psb_long_block_key(key);
      if (pos + (long_len ? 8U : 4U) > extra_end) {
        break;
      }
      const std::uint64_t blen =
          long_len ? rd_be64(data.data() + pos) : rd_be32(data.data() + pos);
      pos += long_len ? 8U : 4U;
      if (pos + blen > extra_end) {
        break;
      }
      const auto bdata = data.subspan(pos, static_cast<std::size_t>(blen));
      pos += static_cast<std::size_t>(blen);
      if ((blen & 1U) != 0U && pos < extra_end) {
        ++pos;
      }

      if (key == "luni") {
        auto uname = read_unicode_string(bdata);
        if (!uname.empty()) {
          pr.rec.item.name = std::move(uname);
        }
      } else if (key == "lsct" || key == "lsdk") {
        if (bdata.size() >= 4U) {
          pr.rec.lsct_type = static_cast<int>(rd_be32(bdata.data()));
          if (bdata.size() >= 12U &&
              std::memcmp(bdata.data() + 4U, "8BIM", 4U) == 0) {
            pr.rec.item.blend = psd_key_to_blend(std::string_view(
                reinterpret_cast<const char*>(bdata.data() + 8U), 4U));
          }
        }
      } else if (key == "TySh") {
        pr.rec.item.kind = layer_kind::text;
        text_layer_data td;
        td.raw_engine_data.assign(bdata.begin(), bdata.end());
        // Extract UTF-8 text payload if stored in our QTXT tag or fallback.
        if (bdata.size() >= 8U && std::memcmp(bdata.data(), "QTXT", 4U) == 0) {
          const std::uint32_t tlen = rd_be32(bdata.data() + 4U);
          if (8U + tlen <= bdata.size()) {
            td.text.assign(reinterpret_cast<const char*>(bdata.data() + 8U),
                           tlen);
          }
        }
        pr.rec.item.text = std::move(td);
      } else if (is_adjustment_key(key)) {
        pr.rec.item.kind = layer_kind::adjustment;
        pr.rec.item.adjustment = adjustment_layer_data{
            key, std::vector<std::uint8_t>(bdata.begin(), bdata.end())};
      } else if (key == "lfx2" || key == "lrFX") {
        pr.rec.item.effects.push_back(layer_effect{
            key, true, std::vector<std::uint8_t>(bdata.begin(), bdata.end())});
      } else {
        pr.rec.item.preserved_blocks.push_back(preserved_block{
            key, "psd_layer_block",
            std::vector<std::uint8_t>(bdata.begin(), bdata.end())});
      }
    }
    pos = extra_end;
    records.push_back(std::move(pr));
  }

  // Decode channel image data for each layer record.
  std::vector<flat_layer_record> flat;
  flat.reserve(records.size());
  for (auto& pr : records) {
    bool has_alpha = false;
    for (const auto& cr : pr.channels) {
      if (cr.id == -1) {
        has_alpha = true;
      }
    }
    const std::uint32_t out_ch = base_ch + (has_alpha ? 1U : 0U);
    pr.rec.item.channel_count = out_ch;
    const std::size_t npix =
        static_cast<std::size_t>(pr.rec.item.width) * pr.rec.item.height;
    if (pr.rec.item.kind == layer_kind::raster && npix > 0U) {
      pr.rec.item.pixels.assign(npix * out_ch * sample_bytes, 0U);
    }

    for (const auto& cr : pr.channels) {
      if (pos + cr.length > data.size()) {
        return qcore::result<std::vector<layer>>::err(qcore::make_error(
            errors::kBadFormat, "truncated PSD channel payload", "image"));
      }
      const auto ch_slice =
          data.subspan(pos, static_cast<std::size_t>(cr.length));
      pos += static_cast<std::size_t>(cr.length);

      if (cr.id == -2 && pr.rec.item.mask.has_value()) {
        auto mres = decode_channel_data(
            ch_slice, channel_decode_spec{pr.rec.item.mask->width,
                                          pr.rec.item.mask->height,
                                          sample_bytes, is_psb});
        if (!mres.has_value()) {
          return qcore::result<std::vector<layer>>::err(mres.error());
        }
        pr.rec.item.mask->pixels = std::move(mres).take_value();
      } else if (pr.rec.item.kind == layer_kind::raster && npix > 0U &&
                 ((cr.id >= 0 && static_cast<std::uint32_t>(cr.id) < base_ch) ||
                  cr.id == -1)) {
        auto cres = decode_channel_data(
            ch_slice, channel_decode_spec{pr.rec.item.width, pr.rec.item.height,
                                          sample_bytes, is_psb});
        if (!cres.has_value()) {
          return qcore::result<std::vector<layer>>::err(cres.error());
        }
        const auto plane = std::move(cres).take_value();
        const std::size_t dst_c =
            (cr.id == -1) ? static_cast<std::size_t>(base_ch)
                          : static_cast<std::size_t>(cr.id);
        for (std::size_t p = 0; p < npix; ++p) {
          std::memcpy(
              pr.rec.item.pixels.data() + (p * out_ch + dst_c) * sample_bytes,
              plane.data() + p * sample_bytes, sample_bytes);
        }
      }
    }
    flat.push_back(std::move(pr.rec));
  }

  return qcore::result<std::vector<layer>>::ok(unflatten_layers_from_psd(flat));
}

qcore::result<std::vector<std::uint8_t>> encode_psd_layer_block(
    const std::vector<layer>& layers,
    bool is_psb,
    bit_depth depth,
    color_mode mode) {
  std::vector<flat_layer_record> flat;
  flatten_layers_for_psd(layers, flat);

  const std::uint32_t base_ch = base_channel_count(mode);
  const std::size_t sample_bytes = bytes_per_sample(depth);

  std::vector<std::uint8_t> out;
  wr_be16(out, static_cast<std::uint16_t>(flat.size()));

  struct encoded_channel {
    std::int16_t id = 0;
    std::vector<std::uint8_t> data;
  };
  std::vector<std::vector<encoded_channel>> all_ch_data;
  all_ch_data.reserve(flat.size());

  for (const auto& rec : flat) {
    const layer& item = rec.item;
    std::vector<encoded_channel> chs;
    const bool has_pixels =
        (item.kind == layer_kind::raster && !item.pixels.empty() &&
         item.width > 0U && item.height > 0U);
    const std::size_t npix =
        static_cast<std::size_t>(item.width) * item.height;
    const bool has_alpha = has_pixels && (item.channel_count > base_ch);

    const auto extract_channel_plane = [&](std::uint32_t ch_idx) {
      std::vector<std::uint8_t> buf;
      wr_be16(buf, 0U);  // raw
      if (!has_pixels) {
        return buf;
      }
      buf.resize(2U + npix * sample_bytes);
      for (std::size_t p = 0; p < npix; ++p) {
        const std::uint8_t* src_ptr =
            item.pixels.data() + (p * item.channel_count + ch_idx) * sample_bytes;
        std::uint8_t* dst_ptr = buf.data() + 2U + p * sample_bytes;
        if (sample_bytes == 4U) {
          convert_plane_host_float_to_be32(
              std::span<const std::uint8_t>(src_ptr, 4U), dst_ptr);
        } else {
          std::memcpy(dst_ptr, src_ptr, sample_bytes);
        }
      }
      return buf;
    };

    if (has_alpha) {
      chs.push_back(encoded_channel{-1, extract_channel_plane(base_ch)});
    }
    for (std::uint32_t c = 0; c < base_ch; ++c) {
      chs.push_back(encoded_channel{static_cast<std::int16_t>(c),
                                    extract_channel_plane(c)});
    }
    if (item.mask.has_value()) {
      std::vector<std::uint8_t> buf;
      wr_be16(buf, 0U);
      if (sample_bytes == 4U && !item.mask->pixels.empty()) {
        buf.resize(2U + item.mask->pixels.size());
        convert_plane_host_float_to_be32(item.mask->pixels, buf.data() + 2U);
      } else {
        buf.insert(buf.end(), item.mask->pixels.begin(),
                   item.mask->pixels.end());
      }
      chs.push_back(encoded_channel{-2, std::move(buf)});
    }

    // Layer bounds
    wr_be32(out, static_cast<std::uint32_t>(item.y));
    wr_be32(out, static_cast<std::uint32_t>(item.x));
    wr_be32(out, static_cast<std::uint32_t>(
                     item.y + static_cast<std::int32_t>(item.height)));
    wr_be32(out, static_cast<std::uint32_t>(
                     item.x + static_cast<std::int32_t>(item.width)));
    wr_be16(out, static_cast<std::uint16_t>(chs.size()));
    for (const auto& c : chs) {
      wr_be16(out, static_cast<std::uint16_t>(c.id));
      wr_len(out, c.data.size(), is_psb);
    }

    out.insert(out.end(), {'8', 'B', 'I', 'M'});
    const auto bkey = blend_to_psd_key(item.blend);
    out.insert(out.end(), bkey.begin(), bkey.end());
    out.push_back(item.opacity);
    out.push_back(0U);  // clipping
    out.push_back(item.visible ? 0U : 0x02U);
    out.push_back(0U);  // filler

    // Extra data
    std::vector<std::uint8_t> extra;
    // 1. Mask
    if (item.mask.has_value()) {
      wr_be32(extra, 20U);
      wr_be32(extra, static_cast<std::uint32_t>(item.mask->y));
      wr_be32(extra, static_cast<std::uint32_t>(item.mask->x));
      wr_be32(extra,
              static_cast<std::uint32_t>(
                  item.mask->y + static_cast<std::int32_t>(item.mask->height)));
      wr_be32(extra,
              static_cast<std::uint32_t>(
                  item.mask->x + static_cast<std::int32_t>(item.mask->width)));
      extra.push_back(item.mask->default_value);
      std::uint8_t mflags = 0U;
      if (!item.mask->enabled) {
        mflags |= 0x02U;
      }
      if (item.mask->inverted) {
        mflags |= 0x04U;
      }
      extra.push_back(mflags);
      extra.push_back(0U);
      extra.push_back(0U);
    } else {
      wr_be32(extra, 0U);
    }
    // 2. Blending ranges (empty)
    wr_be32(extra, 0U);
    // 3. Pascal name padded to 4 bytes
    const std::size_t nlen = std::min<std::size_t>(item.name.size(), 255U);
    extra.push_back(static_cast<std::uint8_t>(nlen));
    extra.insert(extra.end(), item.name.begin(),
                 item.name.begin() + static_cast<std::ptrdiff_t>(nlen));
    const std::size_t pad = ((1U + nlen + 3U) & ~std::size_t{3U}) - (1U + nlen);
    extra.insert(extra.end(), pad, 0U);

    // 4. Tagged blocks: luni, lsct, TySh, adjustment, lfx2, preserved
    if (!item.name.empty()) {
      std::vector<std::uint8_t> luni;
      write_unicode_string(luni, item.name);
      write_tagged_block(extra, "luni", luni, is_psb);
    }
    if (rec.lsct_type != 0) {
      std::vector<std::uint8_t> lsct;
      wr_be32(lsct, static_cast<std::uint32_t>(rec.lsct_type));
      if (rec.lsct_type == 1 || rec.lsct_type == 2) {
        lsct.insert(lsct.end(), {'8', 'B', 'I', 'M'});
        lsct.insert(lsct.end(), bkey.begin(), bkey.end());
      }
      write_tagged_block(extra, "lsct", lsct, is_psb);
    }
    if (item.kind == layer_kind::text && item.text.has_value()) {
      std::vector<std::uint8_t> tysh;
      if (!item.text->raw_engine_data.empty()) {
        tysh = item.text->raw_engine_data;
      } else {
        tysh.insert(tysh.end(), {'Q', 'T', 'X', 'T'});
        wr_be32(tysh, static_cast<std::uint32_t>(item.text->text.size()));
        tysh.insert(tysh.end(), item.text->text.begin(), item.text->text.end());
      }
      write_tagged_block(extra, "TySh", tysh, is_psb);
    }
    if (item.kind == layer_kind::adjustment && item.adjustment.has_value()) {
      write_tagged_block(extra, item.adjustment->kind, item.adjustment->payload,
                         is_psb);
    }
    for (const auto& eff : item.effects) {
      write_tagged_block(extra, eff.kind, eff.payload, is_psb);
    }
    for (const auto& blk : item.preserved_blocks) {
      if (blk.scope == "psd_layer_block") {
        write_tagged_block(extra, blk.tag, blk.bytes, is_psb);
      }
    }

    wr_be32(out, static_cast<std::uint32_t>(extra.size()));
    out.insert(out.end(), extra.begin(), extra.end());
    all_ch_data.push_back(std::move(chs));
  }

  for (const auto& chs : all_ch_data) {
    for (const auto& c : chs) {
      out.insert(out.end(), c.data.begin(), c.data.end());
    }
  }
  if ((out.size() & 1U) != 0U) {
    out.push_back(0U);
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
}

qcore::result<image_document> decode_psd(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < 26U || std::memcmp(bytes.data(), "8BPS", 4U) != 0) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "invalid PSD/PSB 8BPS signature", "image"));
  }
  const std::uint16_t version = rd_be16(bytes.data() + 4U);
  if (version != 1U && version != 2U) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "unsupported PSD version", "image"));
  }
  const bool is_psb = (version == 2U);
  const std::uint32_t height = rd_be32(bytes.data() + 14U);
  const std::uint32_t width = rd_be32(bytes.data() + 18U);
  const std::uint16_t depth_bits = rd_be16(bytes.data() + 22U);
  const std::uint16_t mode_val = rd_be16(bytes.data() + 24U);
  if (width == 0U || height == 0U) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "PSD has zero dimensions", "image"));
  }
  if (depth_bits != 8U && depth_bits != 16U && depth_bits != 32U) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kUnsupportedFeature, "PSD bit depth must be 8, 16, or 32",
        "image"));
  }
  auto mode_res = psd_to_color_mode(mode_val);
  if (!mode_res.has_value()) {
    return qcore::result<image_document>::err(mode_res.error());
  }

  image_document doc;
  doc.width = width;
  doc.height = height;
  doc.mode = mode_res.value();
  doc.depth = static_cast<bit_depth>(depth_bits);
  doc.source_format = is_psb ? format_id::psb : format_id::psd;

  std::size_t pos = 26U;
  // Section 2: Color Mode Data
  if (pos + 4U > bytes.size()) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "truncated PSD color mode section", "image"));
  }
  const std::uint32_t color_len = rd_be32(bytes.data() + pos);
  pos += 4U;
  if (pos + color_len > bytes.size()) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "truncated PSD color mode payload", "image"));
  }
  if (color_len > 0U) {
    doc.add_preserved_block(preserved_block{
        "CLMD", "psd_color_mode",
        std::vector<std::uint8_t>(
            bytes.begin() + static_cast<std::ptrdiff_t>(pos),
            bytes.begin() + static_cast<std::ptrdiff_t>(pos + color_len))});
  }
  pos += color_len;

  // Section 3: Image Resources
  if (pos + 4U > bytes.size()) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "truncated PSD image resources", "image"));
  }
  const std::uint32_t res_len = rd_be32(bytes.data() + pos);
  pos += 4U;
  if (pos + res_len > bytes.size()) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "truncated PSD image resources payload", "image"));
  }
  const std::size_t res_end = pos + res_len;
  while (pos + 12U <= res_end) {
    if (std::memcmp(bytes.data() + pos, "8BIM", 4U) != 0) {
      break;
    }
    pos += 4U;
    const std::uint16_t res_id = rd_be16(bytes.data() + pos);
    pos += 2U;
    const std::uint8_t name_len = bytes[pos++];
    const std::size_t name_pad = ((1U + name_len) & 1U) != 0U ? 1U : 0U;
    if (pos + name_len + name_pad + 4U > res_end) {
      break;
    }
    pos += name_len + name_pad;
    const std::uint32_t rlen = rd_be32(bytes.data() + pos);
    pos += 4U;
    if (pos + rlen > res_end) {
      break;
    }
    const auto rslice = bytes.subspan(pos, rlen);
    pos += rlen + ((rlen & 1U) != 0U ? 1U : 0U);
    if (res_id == 1039U) {
      doc.icc_profile.assign(rslice.begin(), rslice.end());
    } else if (res_id == 1058U) {
      doc.exif_data.assign(rslice.begin(), rslice.end());
    } else {
      doc.add_preserved_block(preserved_block{
          std::to_string(res_id), "psd_resource",
          std::vector<std::uint8_t>(rslice.begin(), rslice.end())});
    }
  }
  pos = res_end;

  // Section 4: Layer and Mask Information
  const std::size_t len_bytes = is_psb ? 8U : 4U;
  if (pos + len_bytes > bytes.size()) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "truncated PSD layer section", "image"));
  }
  const std::uint64_t lm_len =
      is_psb ? rd_be64(bytes.data() + pos) : rd_be32(bytes.data() + pos);
  pos += len_bytes;
  if (pos + lm_len > bytes.size()) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "truncated PSD layer payload", "image"));
  }
  const std::size_t lm_end = pos + static_cast<std::size_t>(lm_len);
  if (lm_len >= len_bytes) {
    const std::uint64_t layer_info_len =
        is_psb ? rd_be64(bytes.data() + pos) : rd_be32(bytes.data() + pos);
    pos += len_bytes;
    if (pos + layer_info_len <= lm_end) {
      auto lres = decode_psd_layer_block(
          bytes.subspan(pos, static_cast<std::size_t>(layer_info_len)), is_psb,
          doc.depth, doc.mode);
      if (!lres.has_value()) {
        return qcore::result<image_document>::err(lres.error());
      }
      doc.layers = std::move(lres).take_value();
      pos += static_cast<std::size_t>(layer_info_len);
    }
    // Global layer mask info
    if (pos + 4U <= lm_end) {
      const std::uint32_t gmask_len = rd_be32(bytes.data() + pos);
      pos += 4U + std::min<std::size_t>(gmask_len, lm_end - (pos + 4U));
    }
    // Global additional tagged blocks (preserved verbatim!)
    while (pos + 12U <= lm_end) {
      if (std::memcmp(bytes.data() + pos, "8BIM", 4U) != 0 &&
          std::memcmp(bytes.data() + pos, "8B64", 4U) != 0) {
        break;
      }
      pos += 4U;
      const std::string key(reinterpret_cast<const char*>(bytes.data() + pos),
                            4U);
      pos += 4U;
      const bool long_len = is_psb && is_psb_long_block_key(key);
      if (pos + (long_len ? 8U : 4U) > lm_end) {
        break;
      }
      const std::uint64_t blen =
          long_len ? rd_be64(bytes.data() + pos) : rd_be32(bytes.data() + pos);
      pos += long_len ? 8U : 4U;
      if (pos + blen > lm_end) {
        break;
      }
      const auto bdata = bytes.subspan(pos, static_cast<std::size_t>(blen));
      pos += static_cast<std::size_t>(blen);
      if ((blen & 1U) != 0U && pos < lm_end) {
        ++pos;
      }
      if (doc.layers.empty() && (key == "Lr16" || key == "Lr32")) {
        auto lres = decode_psd_layer_block(bdata, is_psb, doc.depth, doc.mode);
        if (!lres.has_value()) {
          return qcore::result<image_document>::err(lres.error());
        }
        doc.layers = std::move(lres).take_value();
      } else {
        doc.add_preserved_block(preserved_block{
            key, "psd_global_block",
            std::vector<std::uint8_t>(bdata.begin(), bdata.end())});
      }
    }
  }
  pos = lm_end;

  // Section 5: Merged Image Data (used whenever a PSD is flattened / has no
  // layer section, Review Item 5).
  if (doc.layers.empty() && pos + 2U <= bytes.size()) {
    const std::uint16_t header_channels = rd_be16(bytes.data() + 12U);
    const std::uint32_t base_ch = base_channel_count(doc.mode);
    const std::uint32_t merged_ch =
        std::min<std::uint32_t>(std::max<std::uint32_t>(base_ch, header_channels),
                                base_ch + 1U);
    const std::size_t sample_bytes = bytes_per_sample(doc.depth);
    const std::size_t row_bytes =
        static_cast<std::size_t>(doc.width) * sample_bytes;
    const std::size_t plane_bytes =
        row_bytes * static_cast<std::size_t>(doc.height);
    const std::uint16_t comp = rd_be16(bytes.data() + pos);
    pos += 2U;

    std::vector<std::vector<std::uint8_t>> planes(merged_ch);
    bool decoded_merged = false;
    if (comp == 0U && pos + plane_bytes * merged_ch <= bytes.size()) {
      for (std::uint32_t c = 0; c < merged_ch; ++c) {
        planes[c].assign(
            bytes.begin() + static_cast<std::ptrdiff_t>(pos),
            bytes.begin() + static_cast<std::ptrdiff_t>(pos + plane_bytes));
        if (sample_bytes == 4U) {
          convert_plane_be32_to_host_float(planes[c]);
        }
        pos += plane_bytes;
      }
      decoded_merged = true;
    } else if (comp == 1U) {
      const std::size_t count_bytes = is_psb ? 4U : 2U;
      const std::size_t total_rows =
          static_cast<std::size_t>(header_channels) * doc.height;
      const std::size_t table_bytes = total_rows * count_bytes;
      if (pos + table_bytes <= bytes.size()) {
        std::size_t rle_pos = pos + table_bytes;
        decoded_merged = true;
        for (std::uint32_t c = 0; c < merged_ch && decoded_merged; ++c) {
          planes[c].reserve(plane_bytes);
          for (std::uint32_t y = 0; y < doc.height; ++y) {
            const std::size_t row_idx =
                static_cast<std::size_t>(c) * doc.height + y;
            const std::size_t rlen =
                is_psb ? rd_be32(bytes.data() + pos + row_idx * 4U)
                       : rd_be16(bytes.data() + pos + row_idx * 2U);
            if (rle_pos + rlen > bytes.size()) {
              decoded_merged = false;
              break;
            }
            auto rres =
                decode_packbits(bytes.subspan(rle_pos, rlen), row_bytes);
            if (!rres.has_value()) {
              decoded_merged = false;
              break;
            }
            const auto row = std::move(rres).take_value();
            planes[c].insert(planes[c].end(), row.begin(), row.end());
            rle_pos += rlen;
          }
          if (decoded_merged && sample_bytes == 4U) {
            convert_plane_be32_to_host_float(planes[c]);
          }
        }
      }
    }

    if (decoded_merged) {
      const std::size_t npix =
          static_cast<std::size_t>(doc.width) * doc.height;
      layer bg;
      bg.id = 1;
      bg.kind = layer_kind::raster;
      bg.name = "Background";
      bg.width = doc.width;
      bg.height = doc.height;
      bg.channel_count = merged_ch;
      bg.pixels.assign(npix * merged_ch * sample_bytes, 0U);
      for (std::uint32_t c = 0; c < merged_ch; ++c) {
        for (std::size_t p = 0; p < npix; ++p) {
          std::memcpy(
              bg.pixels.data() + (p * merged_ch + c) * sample_bytes,
              planes[c].data() + p * sample_bytes, sample_bytes);
        }
      }
      doc.layers.push_back(std::move(bg));
    }
  }
  return qcore::result<image_document>::ok(std::move(doc));
}

namespace {

void composite_layers_recursive(const std::vector<layer>& list,
                                std::uint32_t canvas_w,
                                std::uint32_t canvas_h,
                                std::uint32_t base_ch,
                                bit_depth depth,
                                std::vector<double>& accum) {
  const std::size_t sample_bytes = bytes_per_sample(depth);
  const double max_val =
      (depth == bit_depth::bits16) ? 65535.0
                                   : ((depth == bit_depth::bits32) ? 1.0 : 255.0);
  for (const auto& item : list) {
    if (!item.visible || item.opacity == 0U) {
      continue;
    }
    if (item.kind == layer_kind::group) {
      composite_layers_recursive(item.children, canvas_w, canvas_h, base_ch,
                                 depth, accum);
      continue;
    }
    if (item.kind != layer_kind::raster || item.pixels.empty() ||
        item.width == 0U || item.height == 0U) {
      continue;
    }
    const double layer_op = static_cast<double>(item.opacity) / 255.0;
    const bool has_alpha = (item.channel_count > base_ch);
    const auto read_norm = [&](const std::uint8_t* ptr) -> double {
      if (sample_bytes == 1U) {
        return static_cast<double>(*ptr) / 255.0;
      }
      if (sample_bytes == 2U) {
        return static_cast<double>(rd_be16(ptr)) / 65535.0;
      }
      float f = 0.0F;
      std::memcpy(&f, ptr, sizeof(float));
      return static_cast<double>(f);
    };
    for (std::uint32_t ly = 0; ly < item.height; ++ly) {
      const std::int32_t cy = item.y + static_cast<std::int32_t>(ly);
      if (cy < 0 || static_cast<std::uint32_t>(cy) >= canvas_h) {
        continue;
      }
      for (std::uint32_t lx = 0; lx < item.width; ++lx) {
        const std::int32_t cx = item.x + static_cast<std::int32_t>(lx);
        if (cx < 0 || static_cast<std::uint32_t>(cx) >= canvas_w) {
          continue;
        }
        const std::size_t lp =
            (static_cast<std::size_t>(ly) * item.width + lx) *
            item.channel_count * sample_bytes;
        const double pix_a =
            has_alpha ? read_norm(item.pixels.data() + lp + base_ch * sample_bytes)
                      : 1.0;
        const double alpha = std::clamp(pix_a * layer_op, 0.0, 1.0);
        const std::size_t dst_p =
            (static_cast<std::size_t>(cy) * canvas_w +
             static_cast<std::size_t>(cx)) *
            base_ch;
        for (std::uint32_t c = 0; c < base_ch; ++c) {
          const double sv =
              read_norm(item.pixels.data() + lp + c * sample_bytes) * max_val;
          accum[dst_p + c] = sv * alpha + accum[dst_p + c] * (1.0 - alpha);
        }
      }
    }
  }
}

}  // namespace

qcore::result<std::vector<std::uint8_t>> encode_psd(
    const image_document& doc,
    psd_encode_options options) {
  auto valid = validate_document(doc);
  if (!valid.has_value()) {
    return qcore::result<std::vector<std::uint8_t>>::err(valid.error());
  }
  const bool is_psb = options.psb || (doc.source_format == format_id::psb) ||
                      (doc.width > 30000U) || (doc.height > 30000U);

  std::vector<std::uint8_t> out;
  // Section 1: Header (26 bytes)
  out.insert(out.end(), {'8', 'B', 'P', 'S'});
  wr_be16(out, is_psb ? 2U : 1U);
  out.insert(out.end(), 6U, 0U);
  const std::uint32_t base_ch = base_channel_count(doc.mode);
  wr_be16(out, static_cast<std::uint16_t>(base_ch));
  wr_be32(out, doc.height);
  wr_be32(out, doc.width);
  wr_be16(out, static_cast<std::uint16_t>(doc.depth));
  wr_be16(out, color_mode_to_psd(doc.mode));

  // Section 2: Color Mode Data
  const preserved_block* clmd = nullptr;
  for (const auto& blk : doc.preserved_blocks) {
    if (blk.scope == "psd_color_mode") {
      clmd = &blk;
      break;
    }
  }
  if (clmd != nullptr) {
    wr_be32(out, static_cast<std::uint32_t>(clmd->bytes.size()));
    out.insert(out.end(), clmd->bytes.begin(), clmd->bytes.end());
  } else {
    wr_be32(out, 0U);
  }

  // Section 3: Image Resources
  std::vector<std::uint8_t> res;
  const auto append_resource = [&](std::uint16_t id,
                                   std::span<const std::uint8_t> payload) {
    res.insert(res.end(), {'8', 'B', 'I', 'M'});
    wr_be16(res, id);
    res.push_back(0U);
    res.push_back(0U);  // empty Pascal name padded to even
    wr_be32(res, static_cast<std::uint32_t>(payload.size()));
    res.insert(res.end(), payload.begin(), payload.end());
    if ((payload.size() & 1U) != 0U) {
      res.push_back(0U);
    }
  };
  if (!doc.icc_profile.empty()) {
    append_resource(1039U, doc.icc_profile);
  }
  if (!doc.exif_data.empty()) {
    append_resource(1058U, doc.exif_data);
  }
  for (const auto& blk : doc.preserved_blocks) {
    if (blk.scope == "psd_resource") {
      const auto id = detail::parse_integer<std::uint16_t>(blk.tag);
      if (!id.has_value()) {
        return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
            errors::kBadFormat, "preserved PSD resource id is not a number",
            "image"));
      }
      append_resource(id.value(), blk.bytes);
    }
  }
  wr_be32(out, static_cast<std::uint32_t>(res.size()));
  out.insert(out.end(), res.begin(), res.end());

  // Section 4: Layer and Mask Information
  auto lblock_res =
      encode_psd_layer_block(doc.layers, is_psb, doc.depth, doc.mode);
  if (!lblock_res.has_value()) {
    return qcore::result<std::vector<std::uint8_t>>::err(lblock_res.error());
  }
  const auto lblock = std::move(lblock_res).take_value();

  std::vector<std::uint8_t> lm;
  wr_len(lm, lblock.size(), is_psb);
  lm.insert(lm.end(), lblock.begin(), lblock.end());
  wr_be32(lm, 0U);  // global layer mask info
  for (const auto& blk : doc.preserved_blocks) {
    if (blk.scope == "psd_global_block") {
      write_tagged_block(lm, blk.tag, blk.bytes, is_psb);
    }
  }
  wr_len(out, lm.size(), is_psb);
  out.insert(out.end(), lm.begin(), lm.end());

  // Section 5: Real flattened composite (Review Item 6).
  wr_be16(out, 0U);  // raw planar
  const std::size_t npix = static_cast<std::size_t>(doc.width) * doc.height;
  std::vector<double> accum(npix * base_ch, 0.0);
  composite_layers_recursive(doc.layers, doc.width, doc.height, base_ch,
                             doc.depth, accum);
  const std::size_t sample_bytes = bytes_per_sample(doc.depth);
  for (std::uint32_t c = 0; c < base_ch; ++c) {
    for (std::size_t p = 0; p < npix; ++p) {
      const double v = accum[p * base_ch + c];
      if (sample_bytes == 1U) {
        out.push_back(static_cast<std::uint8_t>(
            std::clamp(std::lround(v), 0L, 255L)));
      } else if (sample_bytes == 2U) {
        wr_be16(out, static_cast<std::uint16_t>(
                         std::clamp(std::lround(v), 0L, 65535L)));
      } else {
        const auto f = static_cast<float>(v);
        wr_be32(out, host_float_to_be32(f));
      }
    }
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
}

}  // namespace qcore::image
