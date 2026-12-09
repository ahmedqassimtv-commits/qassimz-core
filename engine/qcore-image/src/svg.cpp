// qcore::image::svg — bounded SVG import and raster renderer (ORDER 56 Commit 8).
// Scope: shapes and paths only (no text layout). Supports paths (M/L/H/V/C/S/Q/T/A/Z
// absolute and relative), basic shapes (rect, circle, ellipse), groups,
// translate/scale transforms, clipPath, solid fills, and linear/radial gradients.
// Always opens read-only and preserves unrepresented elements verbatim.
//
// Apache-2.0 ported/adapted into C++20 from pinned commit
// 45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a (see
// engine/qcore-image/third_party/LICENSE-APACHE, NOTICE, ATTRIBUTION.md).
// Modified for qcore::image::image_document.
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

#include "detail/parse_number.hpp"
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
  const auto parsed = detail::parse_double(s);
  return parsed.value_or(fallback);
}

// ORDER 66 (image audit finding 3): converting a double that lies outside the
// target integer range to that integer is undefined behaviour, and MSVC turns
// it into an arbitrary value. Clamp in double first. parse_num already turns
// a non-finite attribute into its fallback, so the guard below only has to
// cover a finite value that overflows the range.
std::uint32_t clamp_svg_dimension(double value) {
  if (!std::isfinite(value)) {
    return 0U;
  }
  return static_cast<std::uint32_t>(
      std::clamp(value, 1.0, static_cast<double>(kMaxSvgDim)));
}

int clamp_svg_coordinate(double value, double upper) {
  if (!std::isfinite(value)) {
    return 0;
  }
  return static_cast<int>(std::clamp(value, 0.0, upper));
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

struct parsed_path {
  std::vector<std::pair<double, double>> points;
  std::vector<char> unsupported_commands;
};

struct cubic_curve {
  double x0 = 0.0;
  double y0 = 0.0;
  double x1 = 0.0;
  double y1 = 0.0;
  double x2 = 0.0;
  double y2 = 0.0;
  double x3 = 0.0;
  double y3 = 0.0;
};

void sample_cubic(std::vector<std::pair<double, double>>& pts,
                  const cubic_curve& c) {
  constexpr int kSteps = 16;
  for (int s = 1; s <= kSteps; ++s) {
    const double t = static_cast<double>(s) / static_cast<double>(kSteps);
    const double u = 1.0 - t;
    const double x = u * u * u * c.x0 + 3.0 * u * u * t * c.x1 +
                     3.0 * u * t * t * c.x2 + t * t * t * c.x3;
    const double y = u * u * u * c.y0 + 3.0 * u * u * t * c.y1 +
                     3.0 * u * t * t * c.y2 + t * t * t * c.y3;
    pts.emplace_back(x, y);
  }
}

struct quad_curve {
  double x0 = 0.0;
  double y0 = 0.0;
  double x1 = 0.0;
  double y1 = 0.0;
  double x2 = 0.0;
  double y2 = 0.0;
};

void sample_quad(std::vector<std::pair<double, double>>& pts,
                 const quad_curve& q) {
  constexpr int kSteps = 16;
  for (int s = 1; s <= kSteps; ++s) {
    const double t = static_cast<double>(s) / static_cast<double>(kSteps);
    const double u = 1.0 - t;
    const double x = u * u * q.x0 + 2.0 * u * t * q.x1 + t * t * q.x2;
    const double y = u * u * q.y0 + 2.0 * u * t * q.y1 + t * t * q.y2;
    pts.emplace_back(x, y);
  }
}

struct arc_params {
  double x0 = 0.0;
  double y0 = 0.0;
  double rx = 0.0;
  double ry = 0.0;
  double x_rot_deg = 0.0;
  bool large_arc = false;
  bool sweep = false;
  double x1 = 0.0;
  double y1 = 0.0;
};

void sample_arc(std::vector<std::pair<double, double>>& pts,
                const arc_params& a) {
  constexpr double kPi = 3.14159265358979323846;
  double rx = std::abs(a.rx);
  double ry = std::abs(a.ry);
  if (rx < 1e-9 || ry < 1e-9 ||
      (std::abs(a.x1 - a.x0) < 1e-9 && std::abs(a.y1 - a.y0) < 1e-9)) {
    pts.emplace_back(a.x1, a.y1);
    return;
  }
  const double phi = a.x_rot_deg * kPi / 180.0;
  const double cos_phi = std::cos(phi);
  const double sin_phi = std::sin(phi);
  const double dx2 = (a.x0 - a.x1) * 0.5;
  const double dy2 = (a.y0 - a.y1) * 0.5;
  const double x1p = cos_phi * dx2 + sin_phi * dy2;
  const double y1p = -sin_phi * dx2 + cos_phi * dy2;

  const double lambda =
      (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
  if (lambda > 1.0) {
    const double scale = std::sqrt(lambda);
    rx *= scale;
    ry *= scale;
  }

  const double rx2 = rx * rx;
  const double ry2 = ry * ry;
  const double x1p2 = x1p * x1p;
  const double y1p2 = y1p * y1p;
  const double num = std::max(0.0, rx2 * ry2 - rx2 * y1p2 - ry2 * x1p2);
  const double den = std::max(1e-12, rx2 * y1p2 + ry2 * x1p2);
  const double sign = (a.large_arc == a.sweep) ? -1.0 : 1.0;
  const double factor = sign * std::sqrt(num / den);
  const double cxp = factor * (rx * y1p / ry);
  const double cyp = factor * (-ry * x1p / rx);
  const double cx = cos_phi * cxp - sin_phi * cyp + (a.x0 + a.x1) * 0.5;
  const double cy = sin_phi * cxp + cos_phi * cyp + (a.y0 + a.y1) * 0.5;

  struct vec2 {
    double x = 0.0;
    double y = 0.0;
  };
  struct vec2_pair {
    vec2 u;
    vec2 v;
  };
  const auto angle_between = [](vec2_pair vp) -> double {
    const double dot = vp.u.x * vp.v.x + vp.u.y * vp.v.y;
    const double len = std::max(
        1e-12, std::sqrt((vp.u.x * vp.u.x + vp.u.y * vp.u.y) *
                         (vp.v.x * vp.v.x + vp.v.y * vp.v.y)));
    double ang = std::acos(std::clamp(dot / len, -1.0, 1.0));
    if (vp.u.x * vp.v.y - vp.u.y * vp.v.x < 0.0) {
      ang = -ang;
    }
    return ang;
  };

  const vec2 u{(x1p - cxp) / rx, (y1p - cyp) / ry};
  const vec2 v{(-x1p - cxp) / rx, (-y1p - cyp) / ry};
  const double theta1 = angle_between(vec2_pair{vec2{1.0, 0.0}, u});
  double dtheta = angle_between(vec2_pair{u, v});
  if (!a.sweep && dtheta > 0.0) {
    dtheta -= 2.0 * kPi;
  } else if (a.sweep && dtheta < 0.0) {
    dtheta += 2.0 * kPi;
  }

  constexpr int kSteps = 16;
  for (int s = 1; s <= kSteps; ++s) {
    const double t = static_cast<double>(s) / static_cast<double>(kSteps);
    const double ang = theta1 + dtheta * t;
    const double ca = std::cos(ang);
    const double sa = std::sin(ang);
    const double x = cos_phi * rx * ca - sin_phi * ry * sa + cx;
    const double y = sin_phi * rx * ca + cos_phi * ry * sa + cy;
    pts.emplace_back(x, y);
  }
}

parsed_path parse_path_polygon(std::string_view d) {
  parsed_path result;
  auto& pts = result.points;
  std::size_t i = 0;
  char cmd = 0;
  char prev_cmd = 0;
  double cx = 0.0;
  double cy = 0.0;
  double sx = 0.0;
  double sy = 0.0;
  double last_ctrl_x = 0.0;
  double last_ctrl_y = 0.0;

  const auto skip_sep = [&]() {
    while (i < d.size() &&
           (std::isspace(static_cast<unsigned char>(d[i])) != 0 || d[i] == ',')) {
      ++i;
    }
  };

  const auto next_num = [&]() -> double {
    skip_sep();
    const std::size_t start = i;
    if (i < d.size() && (d[i] == '-' || d[i] == '+')) ++i;
    while (i < d.size() &&
           (std::isdigit(static_cast<unsigned char>(d[i])) != 0 || d[i] == '.')) {
      ++i;
    }
    if (i < d.size() && (d[i] == 'e' || d[i] == 'E')) {
      ++i;
      if (i < d.size() && (d[i] == '-' || d[i] == '+')) ++i;
      while (i < d.size() && std::isdigit(static_cast<unsigned char>(d[i])) != 0) {
        ++i;
      }
    }
    return parse_num(std::string(d.substr(start, i - start)));
  };

  const auto next_flag = [&]() -> bool {
    skip_sep();
    if (i < d.size() && (d[i] == '0' || d[i] == '1')) {
      return d[i++] == '1';
    }
    return next_num() != 0.0;
  };

  while (i < d.size()) {
    skip_sep();
    if (i >= d.size()) break;
    if (std::isalpha(static_cast<unsigned char>(d[i])) != 0) {
      cmd = d[i++];
    } else if (cmd == 0) {
      break;
    }

    if (cmd == 'M' || cmd == 'L') {
      cx = next_num();
      cy = next_num();
      if (cmd == 'M') {
        sx = cx;
        sy = cy;
        cmd = 'L';
      }
      pts.emplace_back(cx, cy);
      prev_cmd = 'L';
    } else if (cmd == 'm' || cmd == 'l') {
      cx += next_num();
      cy += next_num();
      if (cmd == 'm') {
        sx = cx;
        sy = cy;
        cmd = 'l';
      }
      pts.emplace_back(cx, cy);
      prev_cmd = 'l';
    } else if (cmd == 'H') {
      cx = next_num();
      pts.emplace_back(cx, cy);
      prev_cmd = 'H';
    } else if (cmd == 'h') {
      cx += next_num();
      pts.emplace_back(cx, cy);
      prev_cmd = 'h';
    } else if (cmd == 'V') {
      cy = next_num();
      pts.emplace_back(cx, cy);
      prev_cmd = 'V';
    } else if (cmd == 'v') {
      cy += next_num();
      pts.emplace_back(cx, cy);
      prev_cmd = 'v';
    } else if (cmd == 'C' || cmd == 'c') {
      const bool rel = (cmd == 'c');
      const double bx = rel ? cx : 0.0;
      const double by = rel ? cy : 0.0;
      const double x1 = bx + next_num();
      const double y1 = by + next_num();
      const double x2 = bx + next_num();
      const double y2 = by + next_num();
      const double x3 = bx + next_num();
      const double y3 = by + next_num();
      sample_cubic(pts, cubic_curve{cx, cy, x1, y1, x2, y2, x3, y3});
      last_ctrl_x = x2;
      last_ctrl_y = y2;
      cx = x3;
      cy = y3;
      prev_cmd = cmd;
    } else if (cmd == 'S' || cmd == 's') {
      const bool rel = (cmd == 's');
      const double bx = rel ? cx : 0.0;
      const double by = rel ? cy : 0.0;
      const bool has_cubic =
          (prev_cmd == 'C' || prev_cmd == 'c' || prev_cmd == 'S' || prev_cmd == 's');
      const double x1 = has_cubic ? (2.0 * cx - last_ctrl_x) : cx;
      const double y1 = has_cubic ? (2.0 * cy - last_ctrl_y) : cy;
      const double x2 = bx + next_num();
      const double y2 = by + next_num();
      const double x3 = bx + next_num();
      const double y3 = by + next_num();
      sample_cubic(pts, cubic_curve{cx, cy, x1, y1, x2, y2, x3, y3});
      last_ctrl_x = x2;
      last_ctrl_y = y2;
      cx = x3;
      cy = y3;
      prev_cmd = cmd;
    } else if (cmd == 'Q' || cmd == 'q') {
      const bool rel = (cmd == 'q');
      const double bx = rel ? cx : 0.0;
      const double by = rel ? cy : 0.0;
      const double x1 = bx + next_num();
      const double y1 = by + next_num();
      const double x2 = bx + next_num();
      const double y2 = by + next_num();
      sample_quad(pts, quad_curve{cx, cy, x1, y1, x2, y2});
      last_ctrl_x = x1;
      last_ctrl_y = y1;
      cx = x2;
      cy = y2;
      prev_cmd = cmd;
    } else if (cmd == 'T' || cmd == 't') {
      const bool rel = (cmd == 't');
      const double bx = rel ? cx : 0.0;
      const double by = rel ? cy : 0.0;
      const bool has_quad =
          (prev_cmd == 'Q' || prev_cmd == 'q' || prev_cmd == 'T' || prev_cmd == 't');
      const double x1 = has_quad ? (2.0 * cx - last_ctrl_x) : cx;
      const double y1 = has_quad ? (2.0 * cy - last_ctrl_y) : cy;
      const double x2 = bx + next_num();
      const double y2 = by + next_num();
      sample_quad(pts, quad_curve{cx, cy, x1, y1, x2, y2});
      last_ctrl_x = x1;
      last_ctrl_y = y1;
      cx = x2;
      cy = y2;
      prev_cmd = cmd;
    } else if (cmd == 'A' || cmd == 'a') {
      const bool rel = (cmd == 'a');
      const double bx = rel ? cx : 0.0;
      const double by = rel ? cy : 0.0;
      const double rx = next_num();
      const double ry = next_num();
      const double rot = next_num();
      const bool large_arc = next_flag();
      const bool sweep = next_flag();
      const double x1 = bx + next_num();
      const double y1 = by + next_num();
      sample_arc(pts, arc_params{cx, cy, rx, ry, rot, large_arc, sweep, x1, y1});
      cx = x1;
      cy = y1;
      prev_cmd = cmd;
    } else if (cmd == 'Z' || cmd == 'z') {
      cx = sx;
      cy = sy;
      pts.emplace_back(cx, cy);
      prev_cmd = cmd;
      cmd = 0;
    } else {
      result.unsupported_commands.push_back(cmd);
      break;
    }
  }
  return result;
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

// ORDER 66 follow-up (image audit): the renderer walks the document with one
// forward tag scan and no element stack, so a document whose tags never close
// used to render whatever the scan reached. A file cut short became a small
// image, and an unbalanced one silently lost every element after the bad tag.
// The tree is validated once, before any pixels are produced. Only structure
// is checked: unknown elements and attributes, missing optional attributes,
// comments, CDATA and processing instructions all stay accepted, because they
// are legitimately optional or ignorable and are not evidence of a broken file.
enum class svg_tree_state : std::uint8_t { complete, truncated, malformed };

bool svg_is_space(char c) {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

std::string_view svg_trim(std::string_view s) {
  std::size_t first = 0U;
  while (first < s.size() && svg_is_space(s[first])) {
    ++first;
  }
  std::size_t last = s.size();
  while (last > first && svg_is_space(s[last - 1U])) {
    --last;
  }
  return s.substr(first, last - first);
}

// Walks every tag and keeps the element stack. `detail` receives the reason a
// refusal happened, for the error message; it is never shown on success.
svg_tree_state validate_svg_tree(std::string_view xml, std::string& detail) {
  constexpr std::size_t kNone = std::string_view::npos;
  std::vector<std::string_view> open;
  bool root_closed = false;
  std::size_t pos = 0U;
  while (pos < xml.size()) {
    const std::size_t lt = xml.find('<', pos);
    if (lt == kNone) {
      break;  // Trailing text after the last tag is not part of the tree.
    }
    if (xml.compare(lt, 4U, "<!--") == 0) {
      const std::size_t end = xml.find("-->", lt + 4U);
      if (end == kNone) {
        detail = "it ends inside a comment";
        return svg_tree_state::truncated;
      }
      pos = end + 3U;
      continue;
    }
    if (xml.compare(lt, 9U, "<![CDATA[") == 0) {
      const std::size_t end = xml.find("]]>", lt + 9U);
      if (end == kNone) {
        detail = "it ends inside a CDATA section";
        return svg_tree_state::truncated;
      }
      pos = end + 3U;
      continue;
    }
    if (xml.compare(lt, 2U, "<?") == 0) {
      const std::size_t end = xml.find("?>", lt + 2U);
      if (end == kNone) {
        detail = "it ends inside a processing instruction";
        return svg_tree_state::truncated;
      }
      pos = end + 2U;
      continue;
    }
    if (xml.compare(lt, 2U, "<!") == 0) {
      // DOCTYPE and other declarations, including an internal subset.
      std::size_t end = lt + 2U;
      int subset = 0;
      for (; end < xml.size(); ++end) {
        const char c = xml[end];
        if (c == '[') {
          ++subset;
        } else if (c == ']' && subset > 0) {
          --subset;
        } else if (c == '>' && subset == 0) {
          break;
        }
      }
      if (end >= xml.size()) {
        detail = "it ends inside a declaration";
        return svg_tree_state::truncated;
      }
      pos = end + 1U;
      continue;
    }
    if (xml.compare(lt, 2U, "</") == 0) {
      const std::size_t gt = xml.find('>', lt + 2U);
      if (gt == kNone) {
        detail = "it ends inside a closing tag";
        return svg_tree_state::truncated;
      }
      const std::string_view name = svg_trim(xml.substr(lt + 2U, gt - lt - 2U));
      if (open.empty()) {
        detail = "a closing </" + std::string(name) + "> has no open element";
        return svg_tree_state::malformed;
      }
      if (open.back() != name) {
        detail = "a closing </" + std::string(name) + "> does not close <" +
                 std::string(open.back()) + ">";
        return svg_tree_state::malformed;
      }
      open.pop_back();
      if (open.empty()) {
        root_closed = true;
      }
      pos = gt + 1U;
      continue;
    }
    // Start tag: find the '>' that ends it, ignoring one inside a quoted
    // attribute value, and remember an unterminated quote as truncation.
    std::size_t gt = lt + 1U;
    char quote = '\0';
    for (; gt < xml.size(); ++gt) {
      const char c = xml[gt];
      if (quote != '\0') {
        if (c == quote) {
          quote = '\0';
        }
      } else if (c == '"' || c == '\'') {
        quote = c;
      } else if (c == '>') {
        break;
      }
    }
    if (gt >= xml.size()) {
      detail = quote != '\0' ? "it ends inside an attribute value"
                             : "it ends inside a tag";
      return svg_tree_state::truncated;
    }
    std::size_t name_end = lt + 1U;
    while (name_end < gt && !svg_is_space(xml[name_end]) && xml[name_end] != '/') {
      ++name_end;
    }
    const std::string_view name = xml.substr(lt + 1U, name_end - lt - 1U);
    if (name.empty()) {
      detail = "it has a tag with no name";
      return svg_tree_state::malformed;
    }
    std::size_t last = gt;
    while (last > lt + 1U && svg_is_space(xml[last - 1U])) {
      --last;
    }
    const bool self_closing = last > lt + 1U && xml[last - 1U] == '/';
    if (open.empty() && root_closed) {
      detail = "it has more than one root element";
      return svg_tree_state::malformed;
    }
    if (self_closing) {
      if (open.empty()) {
        root_closed = true;
      }
    } else {
      open.push_back(name);
    }
    pos = gt + 1U;
  }
  if (!open.empty()) {
    detail = "it ends before <" + std::string(open.back()) + "> is closed";
    return svg_tree_state::truncated;
  }
  return svg_tree_state::complete;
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
  // ORDER 66 follow-up: malformed structure is a file-level refusal. A
  // document that ends before its tree is complete is truncated
  // (kTruncatedDocument, which decode() maps to kImageTruncatedFile); one
  // whose tags are complete but do not nest is a bad format. Either way it is
  // refused rather than rasterized, so a cut-short file never comes back as a
  // small image and an unbalanced one never silently loses elements.
  std::string tree_detail;
  const svg_tree_state tree = validate_svg_tree(xml, tree_detail);
  if (tree == svg_tree_state::truncated) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kTruncatedDocument, "SVG document is truncated: " + tree_detail,
        "image"));
  }
  if (tree == svg_tree_state::malformed) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat,
        "SVG document is not a complete element tree: " + tree_detail,
        "image"));
  }

  std::uint32_t width = 64U;
  std::uint32_t height = 64U;
  std::unordered_map<std::string, svg_gradient> gradients;
  std::unordered_map<std::string, svg_clip_rect> clips;
  std::vector<preserved_block> preserved;
  std::vector<std::string> path_warnings;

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
        if (!w.empty()) width = clamp_svg_dimension(parse_num(w));
        if (!h.empty()) height = clamp_svg_dimension(parse_num(h));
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
      const int x0 =
          clamp_svg_coordinate(std::floor(rx), static_cast<double>(width));
      const int y0 =
          clamp_svg_coordinate(std::floor(ry), static_cast<double>(height));
      const int x1 = clamp_svg_coordinate(std::ceil(rx + rw),
                                          static_cast<double>(width));
      const int y1 = clamp_svg_coordinate(std::ceil(ry + rh),
                                          static_cast<double>(height));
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
      auto parsed = parse_path_polygon(get_attr({tag, "d"}));
      if (!parsed.unsupported_commands.empty()) {
        std::string msg = "SVG <path> contains unsupported command(s): ";
        for (std::size_t k = 0; k < parsed.unsupported_commands.size(); ++k) {
          if (k > 0U) msg += ", ";
          msg.push_back(parsed.unsupported_commands[k]);
        }
        path_warnings.push_back(std::move(msg));
        preserved.push_back(preserved_block{
            "svg_path", "svg_unsupported_path_command",
            std::vector<std::uint8_t>(raw_elem.begin(), raw_elem.end())});
      }
      auto& pts = parsed.points;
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
  doc.mark_read_only(
      "SVG is import-and-render only (shapes and paths; no text layout); "
      "editing and save-back are disabled");
  for (const auto& w : path_warnings) {
    doc.mark_read_only(w);
  }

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
