// qcore::image::pdf — PDF structural importer (Flate-stream page content; no
// font rendering, no placed images) and minimal PDF 1.4 export writer using
// pinned zlib FlateDecode (ORDER 56 Commit 9).
//
// Apache-2.0 ported/adapted into C++20 from pinned commit
// 45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a (see
// engine/qcore-image/third_party/LICENSE-APACHE, NOTICE, ATTRIBUTION.md).
// Modified for qcore::image::image_document.
#include "qcore/image/pdf.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "detail/parse_number.hpp"
#include "detail/zlib_util.hpp"
#include "qcore/error.hpp"
#include "qcore/image/format_errors.hpp"

namespace qcore::image {

namespace {

int parse_int_after(std::string_view text, std::string_view key, int fallback) {
  const std::size_t pos = text.find(key);
  if (pos == std::string_view::npos) {
    return fallback;
  }
  std::size_t i = pos + key.size();
  while (i < text.size() &&
         std::isspace(static_cast<unsigned char>(text[i])) != 0) {
    ++i;
  }
  std::size_t start = i;
  if (i < text.size() && (text[i] == '-' || text[i] == '+')) ++i;
  while (i < text.size() &&
         std::isdigit(static_cast<unsigned char>(text[i])) != 0) {
    ++i;
  }
  if (i == start) {
    return fallback;
  }
  const auto parsed = detail::parse_integer<int>(text.substr(start, i - start));
  return parsed.value_or(fallback);
}

void append_str(std::vector<std::uint8_t>& out, std::string_view s) {
  out.insert(out.end(), s.begin(), s.end());
}

}  // namespace

qcore::result<std::vector<std::uint8_t>> export_pdf(
    const std::vector<image_document>& pages) {
  if (pages.empty()) {
    return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
        errors::kInvalidDocument, "PDF export requires at least one page",
        "image"));
  }
  for (const auto& pg : pages) {
    auto v = validate_document(pg);
    if (!v.has_value()) {
      return qcore::result<std::vector<std::uint8_t>>::err(v.error());
    }
    if (pg.layers.empty() || pg.layers[0].kind != layer_kind::raster ||
        pg.layers[0].pixels.empty()) {
      return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
          errors::kInvalidDocument, "PDF export page requires a raster layer",
          "image"));
    }
  }

  std::vector<std::uint8_t> out;
  append_str(out, "%PDF-1.4\n%\xE2\xE3\xCF\xD3\n");

  // Object numbering:
  // 1: Catalog
  // 2: Pages
  // For page i (0..N-1):
  //   3 + 3*i: Page
  //   4 + 3*i: Image XObject
  //   5 + 3*i: Page content stream
  const std::size_t n = pages.size();
  const std::size_t total_objs = 2U + 3U * n;
  std::vector<std::size_t> offsets(total_objs + 1U, 0U);

  // Obj 1: Catalog
  offsets[1] = out.size();
  append_str(out, "1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n");

  // Obj 2: Pages
  offsets[2] = out.size();
  {
    std::ostringstream ss;
    ss << "2 0 obj\n<< /Type /Pages /Count " << n << " /Kids [";
    for (std::size_t i = 0; i < n; ++i) {
      if (i > 0U) ss << " ";
      ss << (3U + 3U * i) << " 0 R";
    }
    ss << "] >>\nendobj\n";
    append_str(out, ss.str());
  }

  for (std::size_t i = 0; i < n; ++i) {
    const auto& pg = pages[i];
    const auto& src = pg.layers[0];
    const std::size_t page_obj = 3U + 3U * i;
    const std::size_t img_obj = 4U + 3U * i;
    const std::size_t content_obj = 5U + 3U * i;

    // Extract tightly packed 8-bit RGB for DeviceRGB XObject.
    std::vector<std::uint8_t> rgb(
        static_cast<std::size_t>(pg.width) * pg.height * 3U, 0U);
    const std::size_t npix = static_cast<std::size_t>(pg.width) * pg.height;
    for (std::size_t p = 0; p < npix; ++p) {
      if (src.channel_count == 1U) {
        const std::uint8_t g = src.pixels[p];
        rgb[p * 3U + 0U] = g;
        rgb[p * 3U + 1U] = g;
        rgb[p * 3U + 2U] = g;
      } else {
        rgb[p * 3U + 0U] = src.pixels[p * src.channel_count + 0U];
        rgb[p * 3U + 1U] = src.pixels[p * src.channel_count + 1U];
        rgb[p * 3U + 2U] = src.pixels[p * src.channel_count + 2U];
      }
    }
    auto comp_res = detail::zlib_compress(rgb);
    if (!comp_res.has_value()) {
      return qcore::result<std::vector<std::uint8_t>>::err(comp_res.error());
    }
    const auto comp = std::move(comp_res).take_value();

    // Page object
    offsets[page_obj] = out.size();
    {
      std::ostringstream ss;
      ss << page_obj << " 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 "
         << pg.width << " " << pg.height << "] /Resources << /XObject << /Im0 "
         << img_obj << " 0 R >> >> /Contents " << content_obj
         << " 0 R >>\nendobj\n";
      append_str(out, ss.str());
    }

    // Image XObject
    offsets[img_obj] = out.size();
    {
      std::ostringstream ss;
      ss << img_obj << " 0 obj\n<< /Type /XObject /Subtype /Image /Width "
         << pg.width << " /Height " << pg.height
         << " /ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /FlateDecode "
            "/Length "
         << comp.size() << " >>\nstream\n";
      append_str(out, ss.str());
      out.insert(out.end(), comp.begin(), comp.end());
      append_str(out, "\nendstream\nendobj\n");
    }

    // Content stream
    std::ostringstream cs;
    cs << "q " << pg.width << " 0 0 " << pg.height << " 0 0 cm /Im0 Do Q\n";
    const std::string cs_str = cs.str();
    offsets[content_obj] = out.size();
    {
      std::ostringstream ss;
      ss << content_obj << " 0 obj\n<< /Length " << cs_str.size()
         << " >>\nstream\n"
         << cs_str << "endstream\nendobj\n";
      append_str(out, ss.str());
    }
  }

  // Cross-reference table
  const std::size_t xref_off = out.size();
  {
    std::ostringstream ss;
    ss << "xref\n0 " << (total_objs + 1U) << "\n";
    ss << "0000000000 65535 f \n";
    for (std::size_t id = 1U; id <= total_objs; ++id) {
      ss << std::setw(10) << std::setfill('0') << offsets[id]
         << " 00000 n \n";
    }
    ss << "trailer\n<< /Size " << (total_objs + 1U) << " /Root 1 0 R >>\n"
       << "startxref\n"
       << xref_off << "\n%%EOF\n";
    append_str(out, ss.str());
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
}

qcore::result<image_document> import_pdf(std::span<const std::uint8_t> bytes,
                                         pdf_structure_summary* summary_out) {
  const std::string text(reinterpret_cast<const char*>(bytes.data()),
                         bytes.size());
  if (text.size() < 8U || text.rfind("%PDF-", 0U) != 0U) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "invalid PDF header signature", "image"));
  }
  const std::size_t eol = text.find_first_of("\r\n");
  const std::string header_ver =
      (eol == std::string::npos) ? text.substr(0, 8U) : text.substr(0, eol);

  // Locate startxref and validate xref table + trailer.
  const std::size_t sx_pos = text.rfind("startxref");
  if (sx_pos == std::string::npos) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "PDF missing startxref", "image"));
  }
  const int xref_off = parse_int_after(text.substr(sx_pos), "startxref", -1);
  if (xref_off < 0 || static_cast<std::size_t>(xref_off) >= text.size() ||
      text.compare(static_cast<std::size_t>(xref_off), 4U, "xref") != 0) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "PDF invalid xref offset", "image"));
  }

  std::size_t xref_count = 0;
  std::unordered_map<int, std::size_t> obj_offsets;
  {
    std::istringstream xs(text.substr(static_cast<std::size_t>(xref_off)));
    std::string word;
    xs >> word;  // "xref"
    int start_id = 0;
    int count = 0;
    if (xs >> start_id >> count) {
      xref_count = static_cast<std::size_t>(std::max(0, count));
      for (int i = 0; i < count; ++i) {
        std::size_t off = 0;
        int gen = 0;
        std::string flag;
        if (!(xs >> off >> gen >> flag)) {
          break;
        }
        if (flag == "n") {
          obj_offsets[start_id + i] = off;
        }
      }
    }
  }

  const std::size_t tr_pos = text.find("trailer", static_cast<std::size_t>(xref_off));
  const bool has_root =
      (tr_pos != std::string::npos &&
       text.find("/Root", tr_pos) != std::string::npos);
  if (!has_root) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "PDF trailer missing /Root", "image"));
  }

  image_document doc;
  doc.mode = color_mode::rgb;
  doc.depth = bit_depth::bits8;
  doc.source_format = format_id::pdf;

  std::size_t page_count = 0;
  std::uint64_t next_layer_id = 1;

  // Walk objects in deterministic object-ID order.
  std::vector<int> ids;
  ids.reserve(obj_offsets.size());
  for (const auto& kv : obj_offsets) {
    ids.push_back(kv.first);
  }
  std::sort(ids.begin(), ids.end());

  for (const int id : ids) {
    const std::size_t off = obj_offsets[id];
    const std::size_t end_obj = text.find("endobj", off);
    if (end_obj == std::string::npos) {
      continue;
    }
    const std::string_view obj_view(text.data() + off, end_obj - off);
    if (obj_view.find("/Type /Page") != std::string_view::npos &&
        obj_view.find("/Type /Pages") == std::string_view::npos) {
      ++page_count;
    }
    if (obj_view.find("/Subtype /Image") != std::string_view::npos) {
      const int w = parse_int_after(obj_view, "/Width", 0);
      const int h = parse_int_after(obj_view, "/Height", 0);
      const int len = parse_int_after(obj_view, "/Length", 0);
      const bool flate =
          (obj_view.find("/FlateDecode") != std::string_view::npos);
      const std::size_t s_pos = obj_view.find("stream");
      if (w > 0 && h > 0 && len > 0 && s_pos != std::string_view::npos) {
        std::size_t d_start = s_pos + 6U;
        if (d_start < obj_view.size() && obj_view[d_start] == '\r') ++d_start;
        if (d_start < obj_view.size() && obj_view[d_start] == '\n') ++d_start;
        if (off + d_start + static_cast<std::size_t>(len) <= bytes.size()) {
          const auto raw_stream =
              bytes.subspan(off + d_start, static_cast<std::size_t>(len));
          std::vector<std::uint8_t> pixels;
          if (flate) {
            auto inf = detail::zlib_decompress(raw_stream);
            if (!inf.has_value()) {
              return qcore::result<image_document>::err(inf.error());
            }
            pixels = std::move(inf).take_value();
          } else {
            pixels.assign(raw_stream.begin(), raw_stream.end());
          }
          if (doc.width == 0U) {
            doc.width = static_cast<std::uint32_t>(w);
            doc.height = static_cast<std::uint32_t>(h);
          }
          layer l;
          l.id = next_layer_id++;
          l.kind = layer_kind::raster;
          l.name = "Page " + std::to_string(doc.layers.size() + 1U);
          l.width = static_cast<std::uint32_t>(w);
          l.height = static_cast<std::uint32_t>(h);
          l.channel_count = 3U;
          l.pixels = std::move(pixels);
          doc.layers.push_back(std::move(l));
        }
      }
    } else if (obj_view.find("BT") != std::string_view::npos &&
               obj_view.find("Tj") != std::string_view::npos) {
      // Extract editable text runs "(...) Tj" from content stream.
      const std::size_t lp = obj_view.find('(');
      const std::size_t rp =
          (lp != std::string_view::npos) ? obj_view.find(')', lp + 1U)
                                         : std::string_view::npos;
      if (lp != std::string_view::npos && rp != std::string_view::npos) {
        layer tl;
        tl.id = next_layer_id++;
        tl.kind = layer_kind::text;
        tl.name = "PDF Text";
        tl.text = text_layer_data{
            std::string(obj_view.substr(lp + 1U, rp - lp - 1U)),
            "Helvetica",
            12.0F,
            {0, 0, 0, 255},
            {}};
        doc.layers.push_back(std::move(tl));
      }
    }
  }

  if (doc.width == 0U) {
    doc.width = 612U;
    doc.height = 792U;
  }
  if (summary_out != nullptr) {
    summary_out->header_version = header_ver;
    summary_out->xref_entries = xref_count;
    summary_out->page_count = page_count;
    summary_out->has_trailer_root = has_root;
  }
  return qcore::result<image_document>::ok(std::move(doc));
}

}  // namespace qcore::image
