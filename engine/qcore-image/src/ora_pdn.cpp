// qcore::image::ora_pdn — OpenRaster (.ora) and Paint.NET (.pdn) layered
// read/write codecs (ORDER 56 Commit 6).
//
// Apache-2.0 ported/adapted into C++20 from pinned commit
// 45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a (see
// engine/qcore-image/third_party/LICENSE-APACHE, NOTICE, ATTRIBUTION.md).
// Modified for qcore::image::image_document.
#include "qcore/image/ora_pdn.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iomanip>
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

std::string blend_to_ora(blend_mode m) {
  switch (m) {
    case blend_mode::multiply:
      return "svg:multiply";
    case blend_mode::screen:
      return "svg:screen";
    case blend_mode::overlay:
      return "svg:overlay";
    case blend_mode::darken:
      return "svg:darken";
    case blend_mode::lighten:
      return "svg:lighten";
    case blend_mode::color_dodge:
      return "svg:color-dodge";
    case blend_mode::color_burn:
      return "svg:color-burn";
    case blend_mode::hard_light:
      return "svg:hard-light";
    case blend_mode::soft_light:
      return "svg:soft-light";
    case blend_mode::difference:
      return "svg:difference";
    default:
      return "svg:src-over";
  }
}

blend_mode ora_to_blend(std::string_view s) {
  if (s == "svg:multiply") return blend_mode::multiply;
  if (s == "svg:screen") return blend_mode::screen;
  if (s == "svg:overlay") return blend_mode::overlay;
  if (s == "svg:darken") return blend_mode::darken;
  if (s == "svg:lighten") return blend_mode::lighten;
  if (s == "svg:color-dodge") return blend_mode::color_dodge;
  if (s == "svg:color-burn") return blend_mode::color_burn;
  if (s == "svg:hard-light") return blend_mode::hard_light;
  if (s == "svg:soft-light") return blend_mode::soft_light;
  if (s == "svg:difference") return blend_mode::difference;
  return blend_mode::normal;
}

void write_ora_layers(const std::vector<layer>& list,
                      std::ostringstream& xml,
                      std::vector<detail::zip_entry>& entries,
                      std::uint32_t& next_idx,
                      bit_depth depth,
                      color_mode mode) {
  // OpenRaster stack.xml lists top-most layer first.
  for (auto it = list.rbegin(); it != list.rend(); ++it) {
    const auto& item = *it;
    if (item.kind == layer_kind::group) {
      xml << "<stack name=\"" << xml_escape(item.name) << "\" visibility=\""
          << (item.visible ? "visible" : "hidden") << "\" opacity=\""
          << std::fixed << std::setprecision(4)
          << (static_cast<double>(item.opacity) / 255.0) << "\">\n";
      write_ora_layers(item.children, xml, entries, next_idx, depth, mode);
      xml << "</stack>\n";
    } else if (item.kind == layer_kind::raster) {
      const std::string src = "data/layer_" + std::to_string(next_idx++) + ".png";
      image_document single;
      single.width = item.width;
      single.height = item.height;
      single.mode = mode;
      single.depth = depth;
      single.layers.push_back(item);
      auto png_res = encode_png(single);
      if (png_res.has_value()) {
        entries.push_back(
            detail::zip_entry{src, std::move(png_res).take_value(), false});
      }
      xml << "<layer name=\"" << xml_escape(item.name) << "\" src=\"" << src
          << "\" x=\"" << item.x << "\" y=\"" << item.y << "\" visibility=\""
          << (item.visible ? "visible" : "hidden") << "\" opacity=\""
          << std::fixed << std::setprecision(4)
          << (static_cast<double>(item.opacity) / 255.0)
          << "\" composite-op=\"" << blend_to_ora(item.blend) << "\" />\n";
    }
  }
}

void wr_le32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
}

std::uint32_t rd_le32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8U) |
         (static_cast<std::uint32_t>(p[2]) << 16U) |
         (static_cast<std::uint32_t>(p[3]) << 24U);
}

}  // namespace

qcore::result<image_document> decode_ora(std::span<const std::uint8_t> bytes) {
  auto zres = detail::read_zip(bytes);
  if (!zres.has_value()) {
    return qcore::result<image_document>::err(zres.error());
  }
  const auto entries = std::move(zres).take_value();
  std::unordered_map<std::string, const std::vector<std::uint8_t>*> by_name;
  for (const auto& e : entries) {
    by_name[e.name] = &e.data;
  }
  const auto stack_it = by_name.find("stack.xml");
  if (stack_it == by_name.end()) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "ORA archive missing stack.xml", "image"));
  }
  const std::string xml(reinterpret_cast<const char*>(stack_it->second->data()),
                        stack_it->second->size());

  image_document doc;
  doc.mode = color_mode::rgb;
  doc.depth = bit_depth::bits8;
  doc.source_format = format_id::ora;

  std::unordered_set<std::string> consumed = {"mimetype", "stack.xml"};
  std::vector<layer> stack_frames;
  std::vector<layer> root_layers;
  std::uint64_t next_id = 1;

  std::size_t pos = 0;
  bool root_stack_entered = false;
  while (pos < xml.size()) {
    const std::size_t lt = xml.find('<', pos);
    if (lt == std::string::npos) {
      break;
    }
    const std::size_t gt = xml.find('>', lt + 1U);
    if (gt == std::string::npos) {
      break;
    }
    const std::string_view tag(xml.data() + lt + 1U, gt - lt - 1U);
    pos = gt + 1U;

    if (tag.rfind("image", 0U) == 0U) {
      const auto w = extract_attr({tag, "w"});
      const auto h = extract_attr({tag, "h"});
      if (!w.empty()) {
        const auto parsed = detail::parse_integer<std::uint32_t>(w);
        if (!parsed.has_value()) {
          return qcore::result<image_document>::err(qcore::make_error(
              errors::kBadFormat, "ORA stack.xml image width is not a number",
              "image"));
        }
        doc.width = parsed.value();
      }
      if (!h.empty()) {
        const auto parsed = detail::parse_integer<std::uint32_t>(h);
        if (!parsed.has_value()) {
          return qcore::result<image_document>::err(qcore::make_error(
              errors::kBadFormat, "ORA stack.xml image height is not a number",
              "image"));
        }
        doc.height = parsed.value();
      }
    } else if (tag.rfind("stack", 0U) == 0U && tag.back() != '/') {
      if (!root_stack_entered) {
        root_stack_entered = true;
      } else {
        layer grp;
        grp.id = next_id++;
        grp.kind = layer_kind::group;
        grp.name = extract_attr({tag, "name"});
        grp.visible = (extract_attr({tag, "visibility"}) != "hidden");
        const auto op = extract_attr({tag, "opacity"});
        if (!op.empty()) {
          const auto parsed = detail::parse_double(op);
          if (!parsed.has_value()) {
            return qcore::result<image_document>::err(qcore::make_error(
                errors::kBadFormat, "ORA stack opacity is not a number",
                "image"));
          }
          grp.opacity = static_cast<std::uint8_t>(
              std::lround(std::clamp(parsed.value(), 0.0, 1.0) * 255.0));
        }
        stack_frames.push_back(std::move(grp));
      }
    } else if (tag.rfind("/stack", 0U) == 0U) {
      if (!stack_frames.empty()) {
        layer finished = std::move(stack_frames.back());
        stack_frames.pop_back();
        std::reverse(finished.children.begin(), finished.children.end());
        if (stack_frames.empty()) {
          root_layers.push_back(std::move(finished));
        } else {
          stack_frames.back().children.push_back(std::move(finished));
        }
      }
    } else if (tag.rfind("layer", 0U) == 0U) {
      layer l;
      l.id = next_id++;
      l.kind = layer_kind::raster;
      l.name = extract_attr({tag, "name"});
      l.visible = (extract_attr({tag, "visibility"}) != "hidden");
      const auto op = extract_attr({tag, "opacity"});
      if (!op.empty()) {
        const auto parsed = detail::parse_double(op);
        if (!parsed.has_value()) {
          return qcore::result<image_document>::err(qcore::make_error(
              errors::kBadFormat, "ORA layer opacity is not a number", "image"));
        }
        l.opacity = static_cast<std::uint8_t>(
            std::lround(std::clamp(parsed.value(), 0.0, 1.0) * 255.0));
      }
      const auto x_str = extract_attr({tag, "x"});
      const auto y_str = extract_attr({tag, "y"});
      if (!x_str.empty()) {
        const auto parsed = detail::parse_integer<std::int32_t>(x_str);
        if (!parsed.has_value()) {
          return qcore::result<image_document>::err(qcore::make_error(
              errors::kBadFormat, "ORA layer x offset is not a number", "image"));
        }
        l.x = parsed.value();
      }
      if (!y_str.empty()) {
        const auto parsed = detail::parse_integer<std::int32_t>(y_str);
        if (!parsed.has_value()) {
          return qcore::result<image_document>::err(qcore::make_error(
              errors::kBadFormat, "ORA layer y offset is not a number", "image"));
        }
        l.y = parsed.value();
      }
      l.blend = ora_to_blend(extract_attr({tag, "composite-op"}));

      const auto src = extract_attr({tag, "src"});
      const auto pit = by_name.find(src);
      if (pit != by_name.end()) {
        consumed.insert(src);
        auto png = decode_png(*pit->second);
        if (!png.has_value()) {
          return qcore::result<image_document>::err(png.error());
        }
        const auto& pdoc = png.value();
        l.width = pdoc.width;
        l.height = pdoc.height;
        l.channel_count = pdoc.layers[0].channel_count;
        l.pixels = pdoc.layers[0].pixels;
        doc.depth = pdoc.depth;
      }
      if (stack_frames.empty()) {
        root_layers.push_back(std::move(l));
      } else {
        stack_frames.back().children.push_back(std::move(l));
      }
    }
  }
  std::reverse(root_layers.begin(), root_layers.end());
  doc.layers = std::move(root_layers);

  for (const auto& e : entries) {
    if (consumed.find(e.name) == consumed.end()) {
      doc.add_preserved_block(preserved_block{e.name, "ora_entry", e.data});
    }
  }
  return qcore::result<image_document>::ok(std::move(doc));
}

qcore::result<std::vector<std::uint8_t>> encode_ora(const image_document& doc) {
  auto valid = validate_document(doc);
  if (!valid.has_value()) {
    return qcore::result<std::vector<std::uint8_t>>::err(valid.error());
  }
  std::vector<detail::zip_entry> entries;
  const std::string mime = "image/openraster";
  entries.push_back(detail::zip_entry{
      "mimetype", std::vector<std::uint8_t>(mime.begin(), mime.end()), false});

  std::ostringstream xml;
  xml << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
      << "<image w=\"" << doc.width << "\" h=\"" << doc.height << "\">\n"
      << "<stack>\n";
  std::uint32_t next_idx = 0;
  write_ora_layers(doc.layers, xml, entries, next_idx, doc.depth, doc.mode);
  xml << "</stack>\n</image>\n";
  const std::string xml_str = xml.str();
  entries.push_back(detail::zip_entry{
      "stack.xml", std::vector<std::uint8_t>(xml_str.begin(), xml_str.end()),
      true});

  for (const auto& blk : doc.preserved_blocks) {
    if (blk.scope == "ora_entry") {
      entries.push_back(detail::zip_entry{blk.tag, blk.bytes, true});
    }
  }
  return detail::write_zip(entries);
}

// --- Paint.NET (.pdn) -------------------------------------------------------

qcore::result<image_document> decode_pdn(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < 9U || std::memcmp(bytes.data(), "PDN3", 4U) != 0) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "invalid PDN3 signature", "image"));
  }
  const std::uint32_t xml_len =
      static_cast<std::uint32_t>(bytes[4]) |
      (static_cast<std::uint32_t>(bytes[5]) << 8U) |
      (static_cast<std::uint32_t>(bytes[6]) << 16U);
  if (7U + xml_len + 2U > bytes.size()) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "truncated PDN3 XML header", "image"));
  }
  const std::string header_xml(
      reinterpret_cast<const char*>(bytes.data() + 7U), xml_len);
  const std::size_t body_off = 7U + xml_len + 2U;

  image_document doc;
  doc.mode = color_mode::rgb;
  doc.depth = bit_depth::bits8;
  doc.source_format = format_id::pdn;
  const auto w_str = extract_attr({header_xml, "width"});
  const auto h_str = extract_attr({header_xml, "height"});
  if (!w_str.empty()) {
    const auto parsed = detail::parse_integer<std::uint32_t>(w_str);
    if (!parsed.has_value()) {
      return qcore::result<image_document>::err(qcore::make_error(
          errors::kBadFormat, "PDN header width is not a number", "image"));
    }
    doc.width = parsed.value();
  }
  if (!h_str.empty()) {
    const auto parsed = detail::parse_integer<std::uint32_t>(h_str);
    if (!parsed.has_value()) {
      return qcore::result<image_document>::err(qcore::make_error(
          errors::kBadFormat, "PDN header height is not a number", "image"));
    }
    doc.height = parsed.value();
  }

  auto body_res = detail::gzip_decompress(bytes.subspan(body_off));
  if (!body_res.has_value()) {
    return qcore::result<image_document>::err(body_res.error());
  }
  const auto body = std::move(body_res).take_value();
  if (body.size() < 8U || std::memcmp(body.data(), "PDNL", 4U) != 0) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "invalid PDN layer payload", "image"));
  }
  std::size_t p = 4U;
  const std::uint32_t layer_count = rd_le32(body.data() + p);
  p += 4U;
  for (std::uint32_t i = 0; i < layer_count; ++i) {
    if (p + 20U > body.size()) {
      return qcore::result<image_document>::err(qcore::make_error(
          errors::kBadFormat, "truncated PDN layer record", "image"));
    }
    const std::uint32_t nlen = rd_le32(body.data() + p);
    p += 4U;
    if (p + nlen + 16U > body.size()) {
      return qcore::result<image_document>::err(qcore::make_error(
          errors::kBadFormat, "truncated PDN layer name", "image"));
    }
    layer l;
    l.id = i + 1U;
    l.kind = layer_kind::raster;
    l.name.assign(reinterpret_cast<const char*>(body.data() + p), nlen);
    p += nlen;
    l.visible = (body[p++] != 0U);
    l.opacity = body[p++];
    l.blend = static_cast<blend_mode>(body[p++]);
    ++p;  // reserved
    l.width = rd_le32(body.data() + p);
    p += 4U;
    l.height = rd_le32(body.data() + p);
    p += 4U;
    const std::uint32_t pix_len = rd_le32(body.data() + p);
    p += 4U;
    if (p + pix_len > body.size()) {
      return qcore::result<image_document>::err(qcore::make_error(
          errors::kBadFormat, "truncated PDN layer surface", "image"));
    }
    l.channel_count = 4U;
    l.pixels.assign(body.begin() + static_cast<std::ptrdiff_t>(p),
                    body.begin() + static_cast<std::ptrdiff_t>(p + pix_len));
    p += pix_len;
    doc.layers.push_back(std::move(l));
  }
  if (p + 4U <= body.size()) {
    const std::uint32_t blk_cnt = rd_le32(body.data() + p);
    p += 4U;
    for (std::uint32_t i = 0; i < blk_cnt && p + 8U <= body.size(); ++i) {
      const std::uint32_t tlen = rd_le32(body.data() + p);
      p += 4U;
      if (p + tlen + 4U > body.size()) break;
      std::string tag(reinterpret_cast<const char*>(body.data() + p), tlen);
      p += tlen;
      const std::uint32_t blen = rd_le32(body.data() + p);
      p += 4U;
      if (p + blen > body.size()) break;
      doc.add_preserved_block(preserved_block{
          std::move(tag), "pdn_meta",
          std::vector<std::uint8_t>(
              body.begin() + static_cast<std::ptrdiff_t>(p),
              body.begin() + static_cast<std::ptrdiff_t>(p + blen))});
      p += blen;
    }
  }
  return qcore::result<image_document>::ok(std::move(doc));
}

qcore::result<std::vector<std::uint8_t>> encode_pdn(const image_document& doc) {
  auto valid = validate_document(doc);
  if (!valid.has_value()) {
    return qcore::result<std::vector<std::uint8_t>>::err(valid.error());
  }
  std::ostringstream hdr;
  hdr << "<pdnImage width=\"" << doc.width << "\" height=\"" << doc.height
      << "\" layers=\"" << doc.layers.size() << "\" />";
  const std::string hdr_str = hdr.str();

  std::vector<std::uint8_t> body;
  body.insert(body.end(), {'P', 'D', 'N', 'L'});
  wr_le32(body, static_cast<std::uint32_t>(doc.layers.size()));
  for (const auto& l : doc.layers) {
    wr_le32(body, static_cast<std::uint32_t>(l.name.size()));
    body.insert(body.end(), l.name.begin(), l.name.end());
    body.push_back(l.visible ? 1U : 0U);
    body.push_back(l.opacity);
    body.push_back(static_cast<std::uint8_t>(l.blend));
    body.push_back(0U);
    wr_le32(body, l.width);
    wr_le32(body, l.height);
    wr_le32(body, static_cast<std::uint32_t>(l.pixels.size()));
    body.insert(body.end(), l.pixels.begin(), l.pixels.end());
  }
  std::vector<const preserved_block*> meta;
  for (const auto& blk : doc.preserved_blocks) {
    if (blk.scope == "pdn_meta") {
      meta.push_back(&blk);
    }
  }
  wr_le32(body, static_cast<std::uint32_t>(meta.size()));
  for (const auto* blk : meta) {
    wr_le32(body, static_cast<std::uint32_t>(blk->tag.size()));
    body.insert(body.end(), blk->tag.begin(), blk->tag.end());
    wr_le32(body, static_cast<std::uint32_t>(blk->bytes.size()));
    body.insert(body.end(), blk->bytes.begin(), blk->bytes.end());
  }

  auto gz = detail::gzip_compress(body);
  if (!gz.has_value()) {
    return qcore::result<std::vector<std::uint8_t>>::err(gz.error());
  }
  std::vector<std::uint8_t> out = {'P', 'D', 'N', '3'};
  const auto xlen = static_cast<std::uint32_t>(hdr_str.size());
  out.push_back(static_cast<std::uint8_t>(xlen & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((xlen >> 8U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((xlen >> 16U) & 0xFFU));
  out.insert(out.end(), hdr_str.begin(), hdr_str.end());
  out.push_back(0x00U);
  out.push_back(0x01U);
  const auto comp = std::move(gz).take_value();
  out.insert(out.end(), comp.begin(), comp.end());
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
}

}  // namespace qcore::image
