// qcore::image::kra_xcf — Krita (.kra) and GIMP XCF (.xcf) layered
// read/write codecs (ORDER 56 Commit 7).
//
// Apache-2.0 ported/adapted into C++20 from pinned commit
// 45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a (see
// engine/qcore-image/third_party/LICENSE-APACHE, NOTICE, ATTRIBUTION.md).
// Modified for qcore::image::image_document.
#include "qcore/image/kra_xcf.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "detail/parse_number.hpp"
#include "detail/zip_util.hpp"
#include "detail/zlib_util.hpp"
#include "qcore/error.hpp"
#include "qcore/image/format_errors.hpp"
#include "qcore/image/png.hpp"

namespace qcore::image {

namespace {

std::string xml_escape(std::string_view in) {
  std::string out;
  out.reserve(in.size());
  for (const char ch : in) {
    switch (ch) {
      case '&':
        out.append("&amp;");
        break;
      case '"':
        out.append("&quot;");
        break;
      case '<':
        out.append("&lt;");
        break;
      case '>':
        out.append("&gt;");
        break;
      default:
        out.push_back(ch);
        break;
    }
  }
  return out;
}

struct xml_attr_query {
  std::string_view tag;
  std::string_view attr;
};

std::string extract_attr(xml_attr_query q) {
  const std::string needle = std::string(q.attr) + "=\"";
  const std::size_t pos = q.tag.find(needle);
  if (pos == std::string_view::npos) {
    return {};
  }
  const std::size_t start = pos + needle.size();
  const std::size_t end = q.tag.find('"', start);
  if (end == std::string_view::npos) {
    return {};
  }
  return std::string(q.tag.substr(start, end - start));
}

std::string blend_to_kra(blend_mode m) {
  switch (m) {
    case blend_mode::multiply:
      return "multiply";
    case blend_mode::screen:
      return "screen";
    case blend_mode::overlay:
      return "overlay";
    case blend_mode::darken:
      return "darken";
    case blend_mode::lighten:
      return "lighten";
    case blend_mode::difference:
      return "diff";
    default:
      return "normal";
  }
}

blend_mode kra_to_blend(std::string_view s) {
  if (s == "multiply") return blend_mode::multiply;
  if (s == "screen") return blend_mode::screen;
  if (s == "overlay") return blend_mode::overlay;
  if (s == "darken") return blend_mode::darken;
  if (s == "lighten") return blend_mode::lighten;
  if (s == "diff") return blend_mode::difference;
  return blend_mode::normal;
}

void write_kra_layers(const std::vector<layer>& list,
                      std::ostringstream& xml,
                      std::vector<detail::zip_entry>& entries,
                      std::uint32_t& next_idx,
                      bit_depth depth,
                      color_mode mode) {
  for (auto it = list.rbegin(); it != list.rend(); ++it) {
    const auto& item = *it;
    if (item.kind == layer_kind::group) {
      xml << "<layer nodetype=\"grouplayer\" name=\"" << xml_escape(item.name)
          << "\" visible=\"" << (item.visible ? "1" : "0") << "\" opacity=\""
          << static_cast<unsigned>(item.opacity) << "\">\n<layers>\n";
      write_kra_layers(item.children, xml, entries, next_idx, depth, mode);
      xml << "</layers>\n</layer>\n";
    } else if (item.kind == layer_kind::raster) {
      const std::string fname = "layer" + std::to_string(next_idx++);
      const std::string zpath = "document/layers/" + fname + ".png";
      image_document single;
      single.width = item.width;
      single.height = item.height;
      single.mode = mode;
      single.depth = depth;
      single.layers.push_back(item);
      auto png = encode_png(single);
      if (png.has_value()) {
        entries.push_back(
            detail::zip_entry{zpath, std::move(png).take_value(), false});
      }
      xml << "<layer nodetype=\"paintlayer\" name=\"" << xml_escape(item.name)
          << "\" filename=\"" << fname << "\" x=\"" << item.x << "\" y=\""
          << item.y << "\" visible=\"" << (item.visible ? "1" : "0")
          << "\" opacity=\"" << static_cast<unsigned>(item.opacity)
          << "\" compositeop=\"" << blend_to_kra(item.blend) << "\" />\n";
    }
  }
}

std::uint32_t rd_be32(const std::uint8_t* p) {
  return (static_cast<std::uint32_t>(p[0]) << 24U) |
         (static_cast<std::uint32_t>(p[1]) << 16U) |
         (static_cast<std::uint32_t>(p[2]) << 8U) |
         static_cast<std::uint32_t>(p[3]);
}

void wr_be32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
}

void wr_xcf_string(std::vector<std::uint8_t>& out, std::string_view s) {
  wr_be32(out, static_cast<std::uint32_t>(s.size() + 1U));
  out.insert(out.end(), s.begin(), s.end());
  out.push_back(0U);
}

std::string rd_xcf_string(std::span<const std::uint8_t> bytes,
                          std::size_t& pos) {
  if (pos + 4U > bytes.size()) {
    return {};
  }
  const std::uint32_t len = rd_be32(bytes.data() + pos);
  pos += 4U;
  if (len == 0U || pos + len > bytes.size()) {
    return {};
  }
  std::string out(reinterpret_cast<const char*>(bytes.data() + pos),
                  len > 0U ? len - 1U : 0U);
  pos += len;
  return out;
}

}  // namespace

qcore::result<image_document> decode_kra(std::span<const std::uint8_t> bytes) {
  auto zres = detail::read_zip(bytes);
  if (!zres.has_value()) {
    return qcore::result<image_document>::err(zres.error());
  }
  const auto entries = std::move(zres).take_value();
  std::unordered_map<std::string, const std::vector<std::uint8_t>*> by_name;
  for (const auto& e : entries) {
    by_name[e.name] = &e.data;
  }
  const auto doc_it = by_name.find("maindoc.xml");
  if (doc_it == by_name.end()) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "KRA archive missing maindoc.xml", "image"));
  }
  const std::string xml(reinterpret_cast<const char*>(doc_it->second->data()),
                        doc_it->second->size());

  image_document doc;
  doc.mode = color_mode::rgb;
  doc.depth = bit_depth::bits8;
  doc.source_format = format_id::kra;

  std::unordered_set<std::string> consumed = {"mimetype", "maindoc.xml"};
  std::vector<layer> group_stack;
  std::vector<layer> root;
  std::uint64_t next_id = 1;

  std::size_t pos = 0;
  while (pos < xml.size()) {
    const std::size_t lt = xml.find('<', pos);
    if (lt == std::string::npos) break;
    const std::size_t gt = xml.find('>', lt + 1U);
    if (gt == std::string::npos) break;
    const std::string_view tag(xml.data() + lt + 1U, gt - lt - 1U);
    pos = gt + 1U;

    if (tag.rfind("IMAGE", 0U) == 0U) {
      const auto w = extract_attr({tag, "width"});
      const auto h = extract_attr({tag, "height"});
      if (!w.empty()) {
        const auto parsed = detail::parse_integer<std::uint32_t>(w);
        if (!parsed.has_value()) {
          return qcore::result<image_document>::err(qcore::make_error(
              errors::kBadFormat, "KRA maindoc.xml IMAGE width is not a number",
              "image"));
        }
        doc.width = parsed.value();
      }
      if (!h.empty()) {
        const auto parsed = detail::parse_integer<std::uint32_t>(h);
        if (!parsed.has_value()) {
          return qcore::result<image_document>::err(qcore::make_error(
              errors::kBadFormat, "KRA maindoc.xml IMAGE height is not a number",
              "image"));
        }
        doc.height = parsed.value();
      }
    } else if (tag.rfind("layer ", 0U) == 0U) {
      const auto ntype = extract_attr({tag, "nodetype"});
      if (ntype == "grouplayer") {
        layer grp;
        grp.id = next_id++;
        grp.kind = layer_kind::group;
        grp.name = extract_attr({tag, "name"});
        grp.visible = (extract_attr({tag, "visible"}) != "0");
        const auto op = extract_attr({tag, "opacity"});
        if (!op.empty()) {
          const auto parsed = detail::parse_integer<std::uint8_t>(op);
          if (!parsed.has_value()) {
            return qcore::result<image_document>::err(qcore::make_error(
                errors::kBadFormat, "KRA group opacity is not a number",
                "image"));
          }
          grp.opacity = parsed.value();
        }
        group_stack.push_back(std::move(grp));
      } else {
        layer l;
        l.id = next_id++;
        l.kind = layer_kind::raster;
        l.name = extract_attr({tag, "name"});
        l.visible = (extract_attr({tag, "visible"}) != "0");
        const auto op = extract_attr({tag, "opacity"});
        if (!op.empty()) {
          const auto parsed = detail::parse_integer<std::uint8_t>(op);
          if (!parsed.has_value()) {
            return qcore::result<image_document>::err(qcore::make_error(
                errors::kBadFormat, "KRA layer opacity is not a number",
                "image"));
          }
          l.opacity = parsed.value();
        }
        const auto xs = extract_attr({tag, "x"});
        const auto ys = extract_attr({tag, "y"});
        if (!xs.empty()) {
          const auto parsed = detail::parse_integer<std::int32_t>(xs);
          if (!parsed.has_value()) {
            return qcore::result<image_document>::err(qcore::make_error(
                errors::kBadFormat, "KRA layer x offset is not a number",
                "image"));
          }
          l.x = parsed.value();
        }
        if (!ys.empty()) {
          const auto parsed = detail::parse_integer<std::int32_t>(ys);
          if (!parsed.has_value()) {
            return qcore::result<image_document>::err(qcore::make_error(
                errors::kBadFormat, "KRA layer y offset is not a number",
                "image"));
          }
          l.y = parsed.value();
        }
        l.blend = kra_to_blend(extract_attr({tag, "compositeop"}));
        const auto fname = extract_attr({tag, "filename"});
        const std::string zpath = "document/layers/" + fname + ".png";
        const auto pit = by_name.find(zpath);
        if (pit != by_name.end()) {
          consumed.insert(zpath);
          auto png = decode_png(*pit->second);
          if (!png.has_value()) {
            return qcore::result<image_document>::err(png.error());
          }
          l.width = png.value().width;
          l.height = png.value().height;
          l.channel_count = png.value().layers[0].channel_count;
          l.pixels = png.value().layers[0].pixels;
          doc.depth = png.value().depth;
        }
        if (group_stack.empty()) {
          root.push_back(std::move(l));
        } else {
          group_stack.back().children.push_back(std::move(l));
        }
      }
    } else if (tag.rfind("/layer", 0U) == 0U && !group_stack.empty()) {
      layer finished = std::move(group_stack.back());
      group_stack.pop_back();
      std::reverse(finished.children.begin(), finished.children.end());
      if (group_stack.empty()) {
        root.push_back(std::move(finished));
      } else {
        group_stack.back().children.push_back(std::move(finished));
      }
    }
  }
  std::reverse(root.begin(), root.end());
  doc.layers = std::move(root);

  for (const auto& e : entries) {
    if (consumed.find(e.name) == consumed.end()) {
      doc.add_preserved_block(preserved_block{e.name, "kra_entry", e.data});
    }
  }
  return qcore::result<image_document>::ok(std::move(doc));
}

qcore::result<std::vector<std::uint8_t>> encode_kra(const image_document& doc) {
  auto valid = validate_document(doc);
  if (!valid.has_value()) {
    return qcore::result<std::vector<std::uint8_t>>::err(valid.error());
  }
  std::vector<detail::zip_entry> entries;
  const std::string mime = "application/x-krita";
  entries.push_back(detail::zip_entry{
      "mimetype", std::vector<std::uint8_t>(mime.begin(), mime.end()), false});

  std::ostringstream xml;
  xml << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
      << "<DOC syntaxVersion=\"2.0\">\n"
      << "<IMAGE width=\"" << doc.width << "\" height=\"" << doc.height
      << "\" colorspacename=\"RGBA\">\n<layers>\n";
  std::uint32_t next_idx = 0;
  write_kra_layers(doc.layers, xml, entries, next_idx, doc.depth, doc.mode);
  xml << "</layers>\n</IMAGE>\n</DOC>\n";
  const std::string xml_str = xml.str();
  entries.push_back(detail::zip_entry{
      "maindoc.xml", std::vector<std::uint8_t>(xml_str.begin(), xml_str.end()),
      true});

  for (const auto& blk : doc.preserved_blocks) {
    if (blk.scope == "kra_entry") {
      entries.push_back(detail::zip_entry{blk.tag, blk.bytes, true});
    }
  }
  return detail::write_zip(entries);
}

// --- GIMP XCF (.xcf) --------------------------------------------------------

namespace {

constexpr std::uint32_t kXcfPropEnd = 0U;
constexpr std::uint32_t kXcfPropOpacity = 6U;
constexpr std::uint32_t kXcfPropMode = 7U;
constexpr std::uint32_t kXcfPropVisible = 8U;
constexpr std::uint32_t kXcfPropOffsets = 15U;
constexpr std::uint32_t kXcfPropCompression = 17U;
constexpr std::uint32_t kXcfPropFloatOpacity = 33U;

std::uint64_t rd_be64(const std::uint8_t* p) {
  return (static_cast<std::uint64_t>(rd_be32(p)) << 32U) |
         static_cast<std::uint64_t>(rd_be32(p + 4U));
}

int parse_xcf_version(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < 14U) {
    return 0;
  }
  if (bytes[9] == 'v' && bytes[10] >= '0' && bytes[10] <= '9' &&
      bytes[11] >= '0' && bytes[11] <= '9' && bytes[12] >= '0' &&
      bytes[12] <= '9') {
    return (bytes[10] - '0') * 100 + (bytes[11] - '0') * 10 + (bytes[12] - '0');
  }
  return 0;
}

bool rd_xcf_ptr(std::span<const std::uint8_t> bytes,
                std::size_t& pos,
                bool wide_ptrs,
                std::uint64_t& out) {
  const std::size_t need = wide_ptrs ? 8U : 4U;
  if (pos + need > bytes.size()) {
    return false;
  }
  out = wide_ptrs ? rd_be64(bytes.data() + pos)
                  : static_cast<std::uint64_t>(rd_be32(bytes.data() + pos));
  pos += need;
  return true;
}

std::vector<std::uint8_t> decode_xcf_rle_tile(
    std::span<const std::uint8_t> slice,
    std::size_t pixel_count,
    std::uint32_t bpp) {
  std::vector<std::uint8_t> out(pixel_count * bpp, 0U);
  std::size_t pos = 0;
  for (std::uint32_t ch = 0; ch < bpp; ++ch) {
    std::size_t written = 0;
    while (written < pixel_count && pos < slice.size()) {
      const std::uint8_t n = slice[pos++];
      if (n < 127U) {
        if (pos >= slice.size()) break;
        const std::size_t run = static_cast<std::size_t>(n) + 1U;
        const std::uint8_t val = slice[pos++];
        for (std::size_t k = 0; k < run && written < pixel_count; ++k, ++written) {
          out[written * bpp + ch] = val;
        }
      } else if (n == 127U) {
        if (pos + 3U > slice.size()) break;
        const std::size_t run =
            (static_cast<std::size_t>(slice[pos]) << 8U) | slice[pos + 1U];
        const std::uint8_t val = slice[pos + 2U];
        pos += 3U;
        for (std::size_t k = 0; k < run && written < pixel_count; ++k, ++written) {
          out[written * bpp + ch] = val;
        }
      } else if (n == 128U) {
        if (pos + 2U > slice.size()) break;
        const std::size_t lit =
            (static_cast<std::size_t>(slice[pos]) << 8U) | slice[pos + 1U];
        pos += 2U;
        for (std::size_t k = 0; k < lit && written < pixel_count && pos < slice.size();
             ++k, ++written, ++pos) {
          out[written * bpp + ch] = slice[pos];
        }
      } else {
        const std::size_t lit = 256U - static_cast<std::size_t>(n);
        for (std::size_t k = 0; k < lit && written < pixel_count && pos < slice.size();
             ++k, ++written, ++pos) {
          out[written * bpp + ch] = slice[pos];
        }
      }
    }
  }
  return out;
}

std::uint32_t blend_to_xcf_mode(blend_mode m) {
  switch (m) {
    case blend_mode::multiply:
      return 3U;
    case blend_mode::screen:
      return 4U;
    case blend_mode::overlay:
      return 5U;
    case blend_mode::difference:
      return 6U;
    case blend_mode::darken:
      return 9U;
    case blend_mode::lighten:
      return 10U;
    default:
      return 0U;
  }
}

blend_mode xcf_mode_to_blend(std::uint32_t m) {
  switch (m) {
    case 3U:
    case 30U:
      return blend_mode::multiply;
    case 4U:
    case 31U:
      return blend_mode::screen;
    case 5U:
    case 23U:
      return blend_mode::overlay;
    case 6U:
    case 32U:
      return blend_mode::difference;
    case 9U:
    case 35U:
      return blend_mode::darken;
    case 10U:
    case 36U:
      return blend_mode::lighten;
    default:
      return blend_mode::normal;
  }
}

}  // namespace

qcore::result<image_document> decode_xcf(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < 26U || std::memcmp(bytes.data(), "gimp xcf ", 9U) != 0) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "invalid XCF signature", "image"));
  }
  const int version = parse_xcf_version(bytes);
  const bool wide_ptrs = (version >= 11);
  std::size_t pos = 14U;
  const std::uint32_t width = rd_be32(bytes.data() + pos);
  const std::uint32_t height = rd_be32(bytes.data() + pos + 4U);
  const std::uint32_t base_type = rd_be32(bytes.data() + pos + 8U);
  pos += 12U;

  bit_depth depth = bit_depth::bits8;
  if (version >= 4) {
    if (pos + 4U > bytes.size()) {
      return qcore::result<image_document>::err(qcore::make_error(
          errors::kBadFormat, "truncated XCF precision header", "image"));
    }
    const std::uint32_t precision = rd_be32(bytes.data() + pos);
    pos += 4U;
    if (precision == 200U || precision == 250U) {
      depth = bit_depth::bits16;
    } else if (precision >= 300U) {
      depth = bit_depth::bits32;
    }
  }

  image_document doc;
  doc.width = width;
  doc.height = height;
  doc.mode = (base_type == 1U) ? color_mode::grayscale : color_mode::rgb;
  doc.depth = depth;
  doc.source_format = format_id::xcf;

  std::uint8_t compression = 0U;
  while (pos + 8U <= bytes.size()) {
    const std::uint32_t ptype = rd_be32(bytes.data() + pos);
    const std::uint32_t plen = rd_be32(bytes.data() + pos + 4U);
    pos += 8U;
    if (ptype == kXcfPropEnd) {
      break;
    }
    if (pos + plen > bytes.size()) {
      return qcore::result<image_document>::err(qcore::make_error(
          errors::kBadFormat, "truncated XCF image property", "image"));
    }
    if (ptype == kXcfPropCompression && plen >= 1U) {
      compression = bytes[pos];
    } else {
      doc.add_preserved_block(preserved_block{
          std::to_string(ptype), "xcf_prop",
          std::vector<std::uint8_t>(
              bytes.begin() + static_cast<std::ptrdiff_t>(pos),
              bytes.begin() + static_cast<std::ptrdiff_t>(pos + plen))});
    }
    pos += plen;
  }

  // Layer pointer table (null-terminated list of 32-bit or 64-bit offsets).
  std::vector<std::uint64_t> layer_ptrs;
  while (true) {
    std::uint64_t ptr = 0;
    if (!rd_xcf_ptr(bytes, pos, wide_ptrs, ptr) || ptr == 0U) {
      break;
    }
    layer_ptrs.push_back(ptr);
  }

  std::uint64_t next_id = 1;
  for (const std::uint64_t lptr : layer_ptrs) {
    if (lptr + 16U > bytes.size()) {
      return qcore::result<image_document>::err(qcore::make_error(
          errors::kBadFormat, "XCF layer pointer out of bounds", "image"));
    }
    std::size_t lp = static_cast<std::size_t>(lptr);
    layer l;
    l.id = next_id++;
    l.kind = layer_kind::raster;
    l.width = rd_be32(bytes.data() + lp);
    l.height = rd_be32(bytes.data() + lp + 4U);
    const std::uint32_t ltype = rd_be32(bytes.data() + lp + 8U);
    lp += 12U;
    l.name = rd_xcf_string(bytes, lp);
    l.channel_count =
        (ltype == 0U) ? 3U : ((ltype == 1U) ? 4U : ((ltype == 2U) ? 1U : 2U));

    while (lp + 8U <= bytes.size()) {
      const std::uint32_t ptype = rd_be32(bytes.data() + lp);
      const std::uint32_t plen = rd_be32(bytes.data() + lp + 4U);
      lp += 8U;
      if (ptype == kXcfPropEnd) {
        break;
      }
      if (lp + plen > bytes.size()) {
        break;
      }
      if (ptype == kXcfPropOpacity && plen >= 4U) {
        l.opacity = static_cast<std::uint8_t>(
            std::min<std::uint32_t>(255U, rd_be32(bytes.data() + lp)));
      } else if (ptype == kXcfPropFloatOpacity && plen >= 4U) {
        const std::uint32_t bits = rd_be32(bytes.data() + lp);
        float fop = 1.0F;
        std::memcpy(&fop, &bits, sizeof(fop));
        const float clamped = std::clamp(fop, 0.0F, 1.0F);
        l.opacity = static_cast<std::uint8_t>(
            std::clamp(std::lround(clamped * 255.0F), 0L, 255L));
      } else if (ptype == kXcfPropVisible && plen >= 4U) {
        l.visible = (rd_be32(bytes.data() + lp) != 0U);
      } else if (ptype == kXcfPropMode && plen >= 4U) {
        l.blend = xcf_mode_to_blend(rd_be32(bytes.data() + lp));
      } else if (ptype == kXcfPropOffsets && plen >= 8U) {
        l.x = static_cast<std::int32_t>(rd_be32(bytes.data() + lp));
        l.y = static_cast<std::int32_t>(rd_be32(bytes.data() + lp + 4U));
      } else {
        l.preserved_blocks.push_back(preserved_block{
            std::to_string(ptype), "xcf_layer_prop",
            std::vector<std::uint8_t>(
                bytes.begin() + static_cast<std::ptrdiff_t>(lp),
                bytes.begin() + static_cast<std::ptrdiff_t>(lp + plen))});
      }
      lp += plen;
    }

    std::uint64_t hptr = 0;
    if (rd_xcf_ptr(bytes, lp, wide_ptrs, hptr) && hptr != 0U &&
        hptr + 12U <= bytes.size()) {
      std::size_t hp = static_cast<std::size_t>(hptr);
      const std::uint32_t hw = rd_be32(bytes.data() + hp);
      const std::uint32_t hh = rd_be32(bytes.data() + hp + 4U);
      const std::uint32_t bpp = rd_be32(bytes.data() + hp + 8U);
      hp += 12U;
      std::uint64_t lvl_ptr = 0;
      if (rd_xcf_ptr(bytes, hp, wide_ptrs, lvl_ptr) && lvl_ptr != 0U &&
          lvl_ptr + 8U <= bytes.size() && bpp > 0U && bpp <= 32U &&
          hw == l.width && hh == l.height) {
        std::size_t lvp = static_cast<std::size_t>(lvl_ptr) + 8U;
        std::vector<std::uint64_t> tile_ptrs;
        while (true) {
          std::uint64_t tptr = 0;
          if (!rd_xcf_ptr(bytes, lvp, wide_ptrs, tptr) || tptr == 0U) {
            break;
          }
          tile_ptrs.push_back(tptr);
        }
        const std::uint32_t tiles_x = (l.width + 63U) / 64U;
        const std::uint32_t tiles_y = (l.height + 63U) / 64U;
        if (tile_ptrs.size() == 1U && tiles_x == 1U && tiles_y == 1U &&
            tile_ptrs[0] < bytes.size()) {
          const std::size_t t0 = static_cast<std::size_t>(tile_ptrs[0]);
          const auto slice = bytes.subspan(t0);
          const std::size_t px_count =
              static_cast<std::size_t>(l.width) * l.height;
          const std::size_t expected = px_count * bpp;
          if (compression == 1U) {
            l.pixels = decode_xcf_rle_tile(slice, px_count, bpp);
          } else if (compression == 2U) {
            auto inf = detail::zlib_decompress(slice, expected + 64U);
            if (!inf.has_value()) {
              return qcore::result<image_document>::err(inf.error());
            }
            l.pixels = std::move(inf).take_value();
          } else if (slice.size() >= expected) {
            l.pixels.assign(slice.begin(),
                            slice.begin() + static_cast<std::ptrdiff_t>(expected));
          }
        } else if (!tile_ptrs.empty()) {
          l.pixels.assign(static_cast<std::size_t>(l.width) * l.height * bpp, 0U);
          std::size_t ti = 0;
          for (std::uint32_t ty = 0; ty < tiles_y && ti < tile_ptrs.size(); ++ty) {
            const std::uint32_t th = std::min<std::uint32_t>(64U, l.height - ty * 64U);
            for (std::uint32_t tx = 0; tx < tiles_x && ti < tile_ptrs.size();
                 ++tx, ++ti) {
              const std::uint32_t tw =
                  std::min<std::uint32_t>(64U, l.width - tx * 64U);
              const std::size_t t0 = static_cast<std::size_t>(tile_ptrs[ti]);
              if (t0 >= bytes.size()) continue;
              const std::size_t t_end =
                  (ti + 1U < tile_ptrs.size() && tile_ptrs[ti + 1U] > t0 &&
                   tile_ptrs[ti + 1U] <= bytes.size())
                      ? static_cast<std::size_t>(tile_ptrs[ti + 1U])
                      : bytes.size();
              const auto slice = bytes.subspan(t0, t_end - t0);
              const std::size_t px_count = static_cast<std::size_t>(tw) * th;
              const std::size_t expected = px_count * bpp;
              std::vector<std::uint8_t> tile;
              if (compression == 1U) {
                tile = decode_xcf_rle_tile(slice, px_count, bpp);
              } else if (compression == 2U) {
                auto inf = detail::zlib_decompress(slice, expected + 64U);
                if (inf.has_value()) {
                  tile = std::move(inf).take_value();
                }
              } else if (slice.size() >= expected) {
                tile.assign(slice.begin(),
                            slice.begin() + static_cast<std::ptrdiff_t>(expected));
              }
              if (tile.size() < expected) continue;
              for (std::uint32_t row = 0; row < th; ++row) {
                const std::size_t dst_off =
                    ((static_cast<std::size_t>(ty) * 64U + row) * l.width +
                     static_cast<std::size_t>(tx) * 64U) *
                    bpp;
                const std::size_t src_off = static_cast<std::size_t>(row) * tw * bpp;
                std::memcpy(l.pixels.data() + dst_off, tile.data() + src_off,
                            static_cast<std::size_t>(tw) * bpp);
              }
            }
          }
        }
      }
    }
    doc.layers.push_back(std::move(l));
  }
  std::reverse(doc.layers.begin(), doc.layers.end());
  return qcore::result<image_document>::ok(std::move(doc));
}

qcore::result<std::vector<std::uint8_t>> encode_xcf(const image_document& doc) {
  auto valid = validate_document(doc);
  if (!valid.has_value()) {
    return qcore::result<std::vector<std::uint8_t>>::err(valid.error());
  }
  std::vector<std::uint8_t> out;
  const char magic[14] = {'g', 'i', 'm', 'p', ' ', 'x', 'c',
                          'f', ' ', 'v', '0', '0', '3', '\0'};
  out.insert(out.end(), magic, magic + 14);
  wr_be32(out, doc.width);
  wr_be32(out, doc.height);
  wr_be32(out, (doc.mode == color_mode::grayscale) ? 1U : 0U);

  // Image properties: zlib compression (2) + preserved xcf_prop
  wr_be32(out, kXcfPropCompression);
  wr_be32(out, 1U);
  out.push_back(2U);
  for (const auto& blk : doc.preserved_blocks) {
    if (blk.scope == "xcf_prop") {
      const auto tag_number = detail::parse_integer<std::uint32_t>(blk.tag);
      if (!tag_number.has_value()) {
        return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
            errors::kBadFormat, "preserved XCF image property tag is not a number",
            "image"));
      }
      wr_be32(out, tag_number.value());
      wr_be32(out, static_cast<std::uint32_t>(blk.bytes.size()));
      out.insert(out.end(), blk.bytes.begin(), blk.bytes.end());
    }
  }
  wr_be32(out, kXcfPropEnd);
  wr_be32(out, 0U);

  // Reserve layer pointer slots (top-to-bottom order in XCF).
  const std::size_t ptr_table_pos = out.size();
  for (std::size_t i = 0; i < doc.layers.size(); ++i) {
    wr_be32(out, 0U);
  }
  wr_be32(out, 0U);  // end of layers
  wr_be32(out, 0U);  // end of channels

  std::vector<std::uint32_t> layer_offsets;
  for (auto it = doc.layers.rbegin(); it != doc.layers.rend(); ++it) {
    const auto& l = *it;
    layer_offsets.push_back(static_cast<std::uint32_t>(out.size()));
    wr_be32(out, l.width);
    wr_be32(out, l.height);
    const std::uint32_t ltype =
        (doc.mode == color_mode::grayscale)
            ? (l.channel_count == 1U ? 2U : 3U)
            : (l.channel_count == 3U ? 0U : 1U);
    wr_be32(out, ltype);
    wr_xcf_string(out, l.name);

    wr_be32(out, kXcfPropOpacity);
    wr_be32(out, 4U);
    wr_be32(out, l.opacity);

    wr_be32(out, kXcfPropVisible);
    wr_be32(out, 4U);
    wr_be32(out, l.visible ? 1U : 0U);

    wr_be32(out, kXcfPropMode);
    wr_be32(out, 4U);
    wr_be32(out, blend_to_xcf_mode(l.blend));

    wr_be32(out, kXcfPropOffsets);
    wr_be32(out, 8U);
    wr_be32(out, static_cast<std::uint32_t>(l.x));
    wr_be32(out, static_cast<std::uint32_t>(l.y));

    for (const auto& blk : l.preserved_blocks) {
      if (blk.scope == "xcf_layer_prop") {
        const auto tag_number = detail::parse_integer<std::uint32_t>(blk.tag);
        if (!tag_number.has_value()) {
          return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
              errors::kBadFormat,
              "preserved XCF layer property tag is not a number", "image"));
        }
        wr_be32(out, tag_number.value());
        wr_be32(out, static_cast<std::uint32_t>(blk.bytes.size()));
        out.insert(out.end(), blk.bytes.begin(), blk.bytes.end());
      }
    }
    wr_be32(out, kXcfPropEnd);
    wr_be32(out, 0U);

    const std::size_t hptr_pos = out.size();
    wr_be32(out, 0U);  // hierarchy ptr
    wr_be32(out, 0U);  // mask ptr

    const auto h_off = static_cast<std::uint32_t>(out.size());
    out[hptr_pos + 0U] = static_cast<std::uint8_t>((h_off >> 24U) & 0xFFU);
    out[hptr_pos + 1U] = static_cast<std::uint8_t>((h_off >> 16U) & 0xFFU);
    out[hptr_pos + 2U] = static_cast<std::uint8_t>((h_off >> 8U) & 0xFFU);
    out[hptr_pos + 3U] = static_cast<std::uint8_t>(h_off & 0xFFU);

    wr_be32(out, l.width);
    wr_be32(out, l.height);
    wr_be32(out, l.channel_count);
    const auto lvl_off = static_cast<std::uint32_t>(out.size() + 8U);
    wr_be32(out, lvl_off);
    wr_be32(out, 0U);

    // Level header
    wr_be32(out, l.width);
    wr_be32(out, l.height);
    const auto tile_off = static_cast<std::uint32_t>(out.size() + 8U);
    wr_be32(out, tile_off);
    const std::size_t end_tile_pos = out.size();
    wr_be32(out, 0U);

    auto zpix = detail::zlib_compress(l.pixels);
    if (!zpix.has_value()) {
      return qcore::result<std::vector<std::uint8_t>>::err(zpix.error());
    }
    const auto comp = std::move(zpix).take_value();
    out.insert(out.end(), comp.begin(), comp.end());
    const auto end_off = static_cast<std::uint32_t>(out.size());
    out[end_tile_pos + 0U] = static_cast<std::uint8_t>((end_off >> 24U) & 0xFFU);
    out[end_tile_pos + 1U] = static_cast<std::uint8_t>((end_off >> 16U) & 0xFFU);
    out[end_tile_pos + 2U] = static_cast<std::uint8_t>((end_off >> 8U) & 0xFFU);
    out[end_tile_pos + 3U] = static_cast<std::uint8_t>(end_off & 0xFFU);
  }

  for (std::size_t i = 0; i < layer_offsets.size(); ++i) {
    const std::uint32_t off = layer_offsets[i];
    const std::size_t p = ptr_table_pos + i * 4U;
    out[p + 0U] = static_cast<std::uint8_t>((off >> 24U) & 0xFFU);
    out[p + 1U] = static_cast<std::uint8_t>((off >> 16U) & 0xFFU);
    out[p + 2U] = static_cast<std::uint8_t>((off >> 8U) & 0xFFU);
    out[p + 3U] = static_cast<std::uint8_t>(off & 0xFFU);
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
}

}  // namespace qcore::image
