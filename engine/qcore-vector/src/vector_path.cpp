#include "qcore/vector/vector_path.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <string>
#include <utility>

#include "qcore/error.hpp"

namespace qcore::vector {
namespace {

qcore::error make_vector_error(int code, std::string message) {
  return qcore::error{code, std::move(message), "vector"};
}

bool is_finite_point(const point2d& pt) noexcept {
  return std::isfinite(pt.x) && std::isfinite(pt.y);
}

void format_number(std::ostringstream& out, double value) {
  if (value == 0.0) {
    out << '0';
    return;
  }
  const double rounded = std::round(value);
  if (std::fabs(value - rounded) < 1e-9 &&
      std::fabs(rounded) < 1e12) {
    out << static_cast<long long>(rounded);
    return;
  }
  out << std::setprecision(6) << value;
}

}  // namespace

qcore::result<void> vector_path::move_to(point2d pt) {
  if (!is_finite_point(pt)) {
    return qcore::result<void>::err(make_vector_error(
        errors::kVectorInvalidCoordinate, "move_to coordinate must be finite"));
  }
  segments_.push_back(path_segment{segment_kind::move_to, pt, {}, {}});
  return qcore::result<void>::ok();
}

qcore::result<void> vector_path::line_to(point2d pt) {
  if (!is_finite_point(pt)) {
    return qcore::result<void>::err(make_vector_error(
        errors::kVectorInvalidCoordinate, "line_to coordinate must be finite"));
  }
  if (segments_.empty()) {
    return qcore::result<void>::err(make_vector_error(
        errors::kVectorEmptyPath, "line_to requires an active subpath"));
  }
  segments_.push_back(path_segment{segment_kind::line_to, pt, {}, {}});
  return qcore::result<void>::ok();
}

qcore::result<void> vector_path::cubic_to(point2d ctrl1,
                                          point2d ctrl2,
                                          point2d end) {
  if (!is_finite_point(ctrl1) || !is_finite_point(ctrl2) ||
      !is_finite_point(end)) {
    return qcore::result<void>::err(make_vector_error(
        errors::kVectorInvalidCoordinate,
        "cubic_to coordinates must be finite"));
  }
  if (segments_.empty()) {
    return qcore::result<void>::err(make_vector_error(
        errors::kVectorEmptyPath, "cubic_to requires an active subpath"));
  }
  segments_.push_back(path_segment{segment_kind::cubic_to, ctrl1, ctrl2, end});
  return qcore::result<void>::ok();
}

qcore::result<void> vector_path::close() {
  if (segments_.empty()) {
    return qcore::result<void>::err(make_vector_error(
        errors::kVectorEmptyPath, "cannot close an empty path"));
  }
  segments_.push_back(path_segment{segment_kind::close, {}, {}, {}});
  return qcore::result<void>::ok();
}

qcore::result<vector_path> vector_path::make_rect(double x,
                                                  double y,
                                                  double width,
                                                  double height) {
  if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(width) ||
      !std::isfinite(height)) {
    return qcore::result<vector_path>::err(make_vector_error(
        errors::kVectorInvalidCoordinate, "rect parameters must be finite"));
  }
  if (width <= 0.0 || height <= 0.0) {
    return qcore::result<vector_path>::err(make_vector_error(
        errors::kVectorInvalidDimension, "rect width and height must be > 0"));
  }
  vector_path path;
  if (auto r = path.move_to({x, y}); !r.has_value()) {
    return qcore::result<vector_path>::err(r.error());
  }
  if (auto r = path.line_to({x + width, y}); !r.has_value()) {
    return qcore::result<vector_path>::err(r.error());
  }
  if (auto r = path.line_to({x + width, y + height}); !r.has_value()) {
    return qcore::result<vector_path>::err(r.error());
  }
  if (auto r = path.line_to({x, y + height}); !r.has_value()) {
    return qcore::result<vector_path>::err(r.error());
  }
  if (auto r = path.close(); !r.has_value()) {
    return qcore::result<vector_path>::err(r.error());
  }
  return qcore::result<vector_path>::ok(std::move(path));
}

qcore::result<rect2d> vector_path::compute_bounds() const {
  if (segments_.empty()) {
    return qcore::result<rect2d>::err(make_vector_error(
        errors::kVectorEmptyPath, "cannot compute bounds of an empty path"));
  }
  rect2d bounds{std::numeric_limits<double>::infinity(),
                std::numeric_limits<double>::infinity(),
                -std::numeric_limits<double>::infinity(),
                -std::numeric_limits<double>::infinity()};

  const auto include_point = [&bounds](const point2d& pt) {
    bounds.min_x = std::min(bounds.min_x, pt.x);
    bounds.min_y = std::min(bounds.min_y, pt.y);
    bounds.max_x = std::max(bounds.max_x, pt.x);
    bounds.max_y = std::max(bounds.max_y, pt.y);
  };

  for (const path_segment& seg : segments_) {
    switch (seg.kind) {
      case segment_kind::move_to:
      case segment_kind::line_to:
        include_point(seg.p1);
        break;
      case segment_kind::cubic_to:
        include_point(seg.p1);
        include_point(seg.p2);
        include_point(seg.p3);
        break;
      case segment_kind::close:
        break;
    }
  }
  return qcore::result<rect2d>::ok(bounds);
}

std::string vector_path::to_svg_path_data() const {
  std::ostringstream out;
  out.imbue(std::locale::classic());
  for (std::size_t i = 0; i < segments_.size(); ++i) {
    if (i > 0U) {
      out << ' ';
    }
    const path_segment& seg = segments_[i];
    switch (seg.kind) {
      case segment_kind::move_to:
        out << "M ";
        format_number(out, seg.p1.x);
        out << ' ';
        format_number(out, seg.p1.y);
        break;
      case segment_kind::line_to:
        out << "L ";
        format_number(out, seg.p1.x);
        out << ' ';
        format_number(out, seg.p1.y);
        break;
      case segment_kind::cubic_to:
        out << "C ";
        format_number(out, seg.p1.x);
        out << ' ';
        format_number(out, seg.p1.y);
        out << ' ';
        format_number(out, seg.p2.x);
        out << ' ';
        format_number(out, seg.p2.y);
        out << ' ';
        format_number(out, seg.p3.x);
        out << ' ';
        format_number(out, seg.p3.y);
        break;
      case segment_kind::close:
        out << 'Z';
        break;
    }
  }
  return out.str();
}

}  // namespace qcore::vector
