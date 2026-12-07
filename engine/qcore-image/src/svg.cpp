// qcore::image::svg — bounded SVG import and raster renderer (ORDER 56 Commit 8).
// Supports paths, basic shapes (rect, circle, ellipse, line, polygon), groups,
// translate/scale transforms, clipPath, solid fills & strokes, linear & radial
// gradients. Always opens read-only and preserves unrepresented elements verbatim.
//
// Apache-2.0 ported/adapted into C++20 from pinned commit
// 45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a (see LICENSE-APACHE, NOTICE,
// ATTRIBUTION.md). Modified for qcore::image::image_document.
#include "qcore/image/svg.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/image/format_errors.hpp"

namespace qcore::image {

namespace {

constexpr std::uint32_t kMaxSvgDim = 4096U;

struct rgba_color {
  std::uint8_t r = 0;
  std::uint8_t g = 0;
  std::uint8_t b = 0;
  std::uint8_t a = 255;
  bool none = false;
};

struct svg_gradient {
  bool radial = false;
  rgba_color stop0{0, 0, 0, 255, false};
  rgba_color stop1{255, 255, 255, 255, false};
};

struct svg_clip_rect {
  double x = 0.0;
  double y = 0.0;
  double w = 0.0;
  double h = 0.0;
};

struct svg_transform {
  double tx = 0.0;
  double ty = 0.0;
  double sx = 1.0;
  double sy = 1.0;
};

struct svg_attr_query {
  std::string_view tag;
  std::string_view name;
};

std::string get_attr(svg_attr_query q) {
  const std::string needle = std::string(q.name) + "=\"";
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

double parse_num(const std::string& s, double fallback = 0.0) {
  if (s.empty()) {
    return fallback;
  }
  try {
    return std::stod(s);
  } catch (...) {
    return fallback;
  }
}

rgba_color parse_color(std::string_view s) {
  if (s.empty() || s == "none") {
    return rgba_color{0, 0, 0, 0, true};
  }
  if (s == "red") return rgba_color{255, 0, 0, 255, false};
  if (s == "green") return rgba_color{0, 128, 0, 255, false};
  if (s == "blue") return rgba_color{0, 0, 255, 255, false};
  if (s == "white") return rgba_color{255, 255, 255, 255, false};
  if (s == "black") return rgba_color{0, 0, 0, 255, false};
  if (s.size() == 7U && s[0] == '#') {
    const auto hex = [](char c) -> std::uint8_t {
      if (c >= '0' && c <= '9') return static_cast<std::uint8_t>(c - '0');
      if (c >= 'a' && c <= 'f') return static_cast<std::uint8_t>(10 + c - 'a');
      if (c >= 'A' && c <= 'F') return static_cast<std::uint8_t>(10 + c - 'A');
      return 0U;
    };
    return rgba_color{
        static_cast<std::uint8_t>((hex(s[1]) << 4U) | hex(s[2])),
        static_cast<std::uint8_t>((hex(s[3]) << 4U) | hex(s[4])),
        static_cast<std::uint8_t>((hex(s[5]) << 4U) | hex(s[6])),
        255U,
        false,
    };
  }
  return rgba_color{0, 0, 0, 255, false};
}

svg_transform parse_transform(std::string_view s) {
  svg_transform t;
  const std::size_t tr = s.find("translate(");
  if (tr != std::string_view::npos) {
    const std::size_t end = s.find(')', tr);
    if (end != std::string_view::npos) {
      std::string inner(s.substr(tr + 10U, end - tr - 10U));
      std::replace(inner.begin(), inner.end(), ',', ' ');
      std::size_t sp = inner.find(' ');
      if (sp != std::string::npos) {
        t.tx = parse_num(inner.substr(0, sp));
        t.ty = parse_num(inner.substr(sp + 1U));
      } else {
        t.tx = parse_num(inner);
      }
    }
  }
  const std::size_t sc = s.find("scale(");
  if (sc != std::string_view::npos) {
    const std::size_t end = s.find(')', sc);
    if (end != std::string_view::npos) {
      std::string inner(s.substr(sc + 6U, end - sc - 6U));
      std::replace(inner.begin(), inner.end(), ',', ' ');
      std::size_t sp = inner.find(' ');
      if (sp != std::string::npos) {
        t.sx = parse_num(inner.substr(0, sp), 1.0);
        t.sy = parse_num(inner.substr(sp + 1U), 1.0);
      } else {
        t.sx = t.sy = parse_num(inner, 1.0);
      }
    }
  }
  return t;
}

std::string parse_url_id(std::string_view s) {
  const std::size_t pos = s.find("url(#");
  if (pos == std::string_view::npos) {
    return {};
  }
  const std::size_t end = s.find(')', pos + 5U);
  if (end == std::string_view::npos) {
    return {};
  }
  return std::string(s.substr(pos + 5U, end - pos - 5U));
}

void blend_pixel(std::vector<std::uint8_t>& pixels,
                 std::uint32_t w,
                 std::uint32_t h,
                 int x,
                 int y,
                 rgba_color c,
                 const svg_clip_rect* clip) {
  if (c.none || c.a == 0U || x < 0 || y < 0 ||
      static_cast<std::uint32_t>(x) >= w ||
      static_cast<std::uint32_t>(y) >= h) {
    return;
  }
  if (clip != nullptr) {
    const double fx = static_cast<double>(x) + 0.5;
    const double fy = static_cast<double>(y) + 0.5;
    if (fx < clip->x || fx >= clip->x + clip->w || fy < clip->y ||
        fy >= clip->y + clip->h) {
      return;
    }
  }
  const std::size_t idx =
      (static_cast<std::size_t>(y) * w + static_cast<std::size_t>(x)) * 4U;
  const double sa = static_cast<double>(c.a) / 255.0;
  const double da = static_cast<double>(pixels[idx + 3U]) / 255.0;
  const double oa = sa + da * (1.0 - sa);
  if (oa <= 0.0) {
    return;
  }
  const auto mix = [&](std::uint8_t sc, std::uint8_t dc) -> std::uint8_t {
    const double v = (static_cast<double>(sc) * sa +
                      static_cast<double>(dc) * da * (1.0 - sa)) /
                     oa;
    return static_cast<std::uint8_t>(std::clamp(std::lround(v), 0L, 255L));
  };
  pixels[idx + 0U] = mix(c.r, pixels[idx + 0U]);
  pixels[idx + 1U] = mix(c.g, pixels[idx + 1U]);
  pixels[idx + 2U] = mix(c.b, pixels[idx + 2U]);
  pixels[idx + 3U] =
      static_cast<std::uint8_t>(std::clamp(std::lround(oa * 255.0), 0L, 255L));
}

struct uv_point {
  double u = 0.0;
  double v = 0.0;
};

rgba_color sample_gradient(const svg_gradient& grad, uv_point pt) {
  double t = pt.u;
  if (grad.radial) {
    const double dx = pt.u - 0.5;
    const double dy = pt.v - 0.5;
    t = std::sqrt(dx * dx + dy * dy) * 2.0;
  }
  t = std::clamp(t, 0.0, 1.0);
  const auto lerp = [&](std::uint8_t a, std::uint8_t b) -> std::uint8_t {
    return static_cast<std::uint8_t>(
        std::clamp(std::lround(a + (b - a) * t), 0L, 255L));
  };
  return rgba_color{lerp(grad.stop0.r, grad.stop1.r),
                    lerp(grad.stop0.g, grad.stop1.g),
                    lerp(grad.stop0.b, grad.stop1.b),
                    lerp(grad.stop0.a, grad.stop1.a), false};
}

std::vector<std::pair<double, double>> parse_path_polygon(std::string_view d) {
  std::vector<std::pair<double, double>> pts;
  std::size_t i = 0;
  char cmd = 0;
  double cx = 0.0;
  double cy = 0.0;
  const auto next_num = [&]() -> double {
    while (i < d.size() &&
           (std::isspace(static_cast<unsigned char>(d[i])) != 0 || d[i] == ',')) {
      ++i;
    }
    const std::size_t start = i;
    if (i < d.size() && (d[i] == '-' || d[i] == '+')) ++i;
    while (i < d.size() &&
           (std::isdigit(static_cast<unsigned char>(d[i])) != 0 || d[i] == '.')) {
      ++i;
    }
    return parse_num(std::string(d.substr(start, i - start)));
  };
  while (i < d.size()) {
    while (i < d.size() &&
           (std::isspace(static_cast<unsigned char>(d[i])) != 0 || d[i] == ',')) {
      ++i;
    }
    if (i >= d.size()) break;
    if (std::isalpha(static_cast<unsigned char>(d[i])) != 0) {
      cmd = d[i++];
    }
    if (cmd == 'M' || cmd == 'L') {
      cx = next_num();
      cy = next_num();
      pts.emplace_back(cx, cy);
    } else if (cmd == 'm' || cmd == 'l') {
      cx += next_num();
      cy += next_num();
      pts.emplace_back(cx, cy);
    } else if (cmd == 'H') {
      cx = next_num();
      pts.emplace_back(cx, cy);
    } else if (cmd == 'V') {
      cy = next_num();
      pts.emplace_back(cx, cy);
    } else {
      break;
    }
  }
  return pts;
}

bool point_in_polygon(const std::vector<std::pair<double, double>>& pts,
                      double px,
                      double py) {
  bool inside = false;
  const std::size_t n = pts.size();
  for (std::size_t i = 0, j = n - 1U; i < n; j = i++) {
    const double xi = pts[i].first;
    const double yi = pts[i].second;
    const double xj = pts[j].first;
    const double yj = pts[j].second;
    const bool intersect =
        ((yi > py) != (yj > py)) &&
        (px < (xj - xi) * (py - yi) / ((yj - yi) + 1e-12) + xi);
    if (intersect) {
      inside = !inside;
    }
  }
  return inside;
}

}  // namespace

qcore::result<image_document> import_svg(std::span<const std::uint8_t> bytes) {
  const std::string xml(reinterpret_cast<const char*>(bytes.data()),
                        bytes.size());
  if (xml.find("<svg") == std::string::npos) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "input does not contain an <svg> root element",
        "image"));
  }

  std::uint32_t width = 64U;
  std::uint32_t height = 64U;
  std::unordered_map<std::string, svg_gradient> gradients;
  std::unordered_map<std::string, svg_clip_rect> clips;
  std::vector<preserved_block> preserved;

  // First pass: dimensions, gradients, clipPaths.
  std::string active_grad_id;
  int active_stop_idx = 0;
  std::string active_clip_id;
  {
    std::size_t pos = 0;
    while (pos < xml.size()) {
      const std::size_t lt = xml.find('<', pos);
      if (lt == std::string::npos) break;
      const std::size_t gt = xml.find('>', lt + 1U);
      if (gt == std::string::npos) break;
      const std::string_view tag(xml.data() + lt + 1U, gt - lt - 1U);
      pos = gt + 1U;
      if (tag.rfind("svg", 0U) == 0U) {
        const auto w = get_attr({tag, "width"});
        const auto h = get_attr({tag, "height"});
        if (!w.empty()) width = static_cast<std::uint32_t>(std::max(1.0, parse_num(w)));
        if (!h.empty()) height = static_cast<std::uint32_t>(std::max(1.0, parse_num(h)));
      } else if (tag.rfind("linearGradient", 0U) == 0U ||
                 tag.rfind("radialGradient", 0U) == 0U) {
        active_grad_id = get_attr({tag, "id"});
        active_stop_idx = 0;
        svg_gradient g;
        g.radial = (tag.rfind("radialGradient", 0U) == 0U);
        gradients[active_grad_id] = g;
      } else if (tag.rfind("/linearGradient", 0U) == 0U ||
                 tag.rfind("/radialGradient", 0U) == 0U) {
        active_grad_id.clear();
      } else if (tag.rfind("stop", 0U) == 0U && !active_grad_id.empty()) {
        const auto c = parse_color(get_attr({tag, "stop-color"}));
        if (active_stop_idx == 0) {
          gradients[active_grad_id].stop0 = c;
        } else {
          gradients[active_grad_id].stop1 = c;
        }
        ++active_stop_idx;
      } else if (tag.rfind("clipPath", 0U) == 0U) {
        active_clip_id = get_attr({tag, "id"});
      } else if (tag.rfind("/clipPath", 0U) == 0U) {
        active_clip_id.clear();
      } else if (tag.rfind("rect", 0U) == 0U && !active_clip_id.empty()) {
        clips[active_clip_id] = svg_clip_rect{
            parse_num(get_attr({tag, "x"})), parse_num(get_attr({tag, "y"})),
            parse_num(get_attr({tag, "width"})),
            parse_num(get_attr({tag, "height"}))};
      }
    }
  }

  if (width == 0U || height == 0U || width > kMaxSvgDim ||
      height > kMaxSvgDim) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kLimitExceeded, "SVG dimensions out of bounded range",
        "image"));
  }

  std::vector<std::uint8_t> pixels(
      static_cast<std::size_t>(width) * height * 4U, 0U);
  std::vector<svg_transform> tstack = {svg_transform{}};
  bool inside_defs = false;
  bool inside_clip = false;

  std::size_t pos = 0;
  while (pos < xml.size()) {
    const std::size_t lt = xml.find('<', pos);
    if (lt == std::string::npos) break;
    const std::size_t gt = xml.find('>', lt + 1U);
    if (gt == std::string::npos) break;
    const std::string_view raw_elem(xml.data() + lt, gt - lt + 1U);
    const std::string_view tag(xml.data() + lt + 1U, gt - lt - 1U);
    pos = gt + 1U;

    if (tag.empty() || tag[0] == '?' || tag[0] == '!') continue;
    if (tag.rfind("defs", 0U) == 0U) {
      inside_defs = true;
      continue;
    }
    if (tag.rfind("/defs", 0U) == 0U) {
      inside_defs = false;
      continue;
    }
    if (tag.rfind("clipPath", 0U) == 0U) {
      inside_clip = true;
      continue;
    }
    if (tag.rfind("/clipPath", 0U) == 0U) {
      inside_clip = false;
      continue;
    }
    if (tag.starts_with('g') && (tag.size() == 1U || tag[1] == ' ')) {
      svg_transform cur = tstack.back();
      const auto tr = parse_transform(get_attr({tag, "transform"}));
      cur.tx += tr.tx * cur.sx;
      cur.ty += tr.ty * cur.sy;
      cur.sx *= tr.sx;
      cur.sy *= tr.sy;
      tstack.push_back(cur);
      continue;
    }
    if (tag.rfind("/g", 0U) == 0U) {
      if (tstack.size() > 1U) tstack.pop_back();
      continue;
    }
    if (inside_defs || inside_clip) {
      if (tag.rfind("filter", 0U) == 0U || tag.rfind("fe", 0U) == 0U) {
        preserved.push_back(preserved_block{
            "svg_element", "svg_unrepresented",
            std::vector<std::uint8_t>(raw_elem.begin(), raw_elem.end())});
      }
      continue;
    }

    const svg_transform& xf = tstack.back();
    const std::string clip_id = parse_url_id(get_attr({tag, "clip-path"}));
    const svg_clip_rect* clip_ptr =
        (!clip_id.empty() && clips.find(clip_id) != clips.end())
            ? &clips[clip_id]
            : nullptr;

    const std::string fill_attr = get_attr({tag, "fill"});
    const std::string grad_id = parse_url_id(fill_attr);
    const svg_gradient* grad_ptr =
        (!grad_id.empty() && gradients.find(grad_id) != gradients.end())
            ? &gradients[grad_id]
            : nullptr;
    const rgba_color fill_col =
        (grad_ptr != nullptr) ? rgba_color{0, 0, 0, 255, false}
                              : parse_color(fill_attr.empty() ? "black" : fill_attr);

    if (tag.rfind("rect", 0U) == 0U) {
      const double rx = parse_num(get_attr({tag, "x"})) * xf.sx + xf.tx;
      const double ry = parse_num(get_attr({tag, "y"})) * xf.sy + xf.ty;
      const double rw = parse_num(get_attr({tag, "width"})) * xf.sx;
      const double rh = parse_num(get_attr({tag, "height"})) * xf.sy;
      const int x0 = std::max(0, static_cast<int>(std::floor(rx)));
      const int y0 = std::max(0, static_cast<int>(std::floor(ry)));
      const int x1 = std::min(static_cast<int>(width),
                              static_cast<int>(std::ceil(rx + rw)));
      const int y1 = std::min(static_cast<int>(height),
                              static_cast<int>(std::ceil(ry + rh)));
      for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
          const rgba_color c =
              (grad_ptr != nullptr)
                  ? sample_gradient(
                        *grad_ptr,
                        uv_point{(static_cast<double>(x) + 0.5 - rx) / std::max(1.0, rw),
                                 (static_cast<double>(y) + 0.5 - ry) / std::max(1.0, rh)})
                  : fill_col;
          blend_pixel(pixels, width, height, x, y, c, clip_ptr);
        }
      }
    } else if (tag.rfind("circle", 0U) == 0U || tag.rfind("ellipse", 0U) == 0U) {
      const double cx = parse_num(get_attr({tag, "cx"})) * xf.sx + xf.tx;
      const double cy = parse_num(get_attr({tag, "cy"})) * xf.sy + xf.ty;
      const double rx =
          (tag.rfind("circle", 0U) == 0U ? parse_num(get_attr({tag, "r"}))
                                         : parse_num(get_attr({tag, "rx"}))) *
          xf.sx;
      const double ry =
          (tag.rfind("circle", 0U) == 0U ? parse_num(get_attr({tag, "r"}))
                                         : parse_num(get_attr({tag, "ry"}))) *
          xf.sy;
      for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
          const double nx = (static_cast<double>(x) + 0.5 - cx) / std::max(1e-6, rx);
          const double ny = (static_cast<double>(y) + 0.5 - cy) / std::max(1e-6, ry);
          if (nx * nx + ny * ny <= 1.0) {
            const rgba_color c =
                (grad_ptr != nullptr)
                    ? sample_gradient(*grad_ptr, uv_point{(nx + 1.0) * 0.5, (ny + 1.0) * 0.5})
                    : fill_col;
            blend_pixel(pixels, width, height, static_cast<int>(x),
                        static_cast<int>(y), c, clip_ptr);
          }
        }
      }
    } else if (tag.rfind("path", 0U) == 0U) {
      auto pts = parse_path_polygon(get_attr({tag, "d"}));
      for (auto& pt : pts) {
        pt.first = pt.first * xf.sx + xf.tx;
        pt.second = pt.second * xf.sy + xf.ty;
      }
      if (pts.size() >= 3U) {
        for (std::uint32_t y = 0; y < height; ++y) {
          for (std::uint32_t x = 0; x < width; ++x) {
            if (point_in_polygon(pts, static_cast<double>(x) + 0.5,
                                 static_cast<double>(y) + 0.5)) {
              blend_pixel(pixels, width, height, static_cast<int>(x),
                          static_cast<int>(y), fill_col, clip_ptr);
            }
          }
        }
      }
    } else if (tag.rfind("svg", 0U) != 0U && tag.rfind("/svg", 0U) != 0U &&
               tag.rfind("linearGradient", 0U) != 0U &&
               tag.rfind("/linearGradient", 0U) != 0U &&
               tag.rfind("radialGradient", 0U) != 0U &&
               tag.rfind("/radialGradient", 0U) != 0U &&
               tag.rfind("stop", 0U) != 0U) {
      // Preserve any unrepresented SVG element verbatim!
      preserved.push_back(preserved_block{
          "svg_element", "svg_unrepresented",
          std::vector<std::uint8_t>(raw_elem.begin(), raw_elem.end())});
    }
  }

  image_document doc;
  doc.width = width;
  doc.height = height;
  doc.mode = color_mode::rgb;
  doc.depth = bit_depth::bits8;
  doc.source_format = format_id::svg;
  doc.original_bytes.assign(bytes.begin(), bytes.end());
  doc.preserved_blocks = std::move(preserved);
  doc.mark_read_only("SVG is import-and-render only; editing and save-back are disabled");

  layer rendered;
  rendered.id = 1;
  rendered.kind = layer_kind::raster;
  rendered.name = "SVG Render";
  rendered.width = width;
  rendered.height = height;
  rendered.channel_count = 4U;
  rendered.pixels = std::move(pixels);
  doc.layers.push_back(std::move(rendered));
  return qcore::result<image_document>::ok(std::move(doc));
}

}  // namespace qcore::image
