// qcore::vector — Illustrator/AGM-class 2D Bezier vector path model (Stage A).
// Shared by VectorDraft, UIDraft, PhotoDraft (Shape Layers), and EffectDraft.
// Pure C++20; zero vendor dependencies.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "qcore/result.hpp"

namespace qcore::vector {

namespace errors {
inline constexpr int kVectorInvalidCoordinate = 18001;
inline constexpr int kVectorEmptyPath = 18002;
inline constexpr int kVectorInvalidDimension = 18003;
}  // namespace errors

struct point2d {
  double x = 0.0;
  double y = 0.0;

  bool operator==(const point2d& other) const noexcept = default;
};

struct rect2d {
  double min_x = 0.0;
  double min_y = 0.0;
  double max_x = 0.0;
  double max_y = 0.0;

  [[nodiscard]] double width() const noexcept { return max_x - min_x; }
  [[nodiscard]] double height() const noexcept { return max_y - min_y; }
};

enum class segment_kind : std::uint8_t {
  move_to,
  line_to,
  cubic_to,
  close,
};

struct path_segment {
  segment_kind kind = segment_kind::move_to;
  point2d p1;
  point2d p2;
  point2d p3;
};

class vector_path {
 public:
  [[nodiscard]] qcore::result<void> move_to(point2d pt);
  [[nodiscard]] qcore::result<void> line_to(point2d pt);
  [[nodiscard]] qcore::result<void> cubic_to(point2d ctrl1,
                                             point2d ctrl2,
                                             point2d end);
  [[nodiscard]] qcore::result<void> close();

  [[nodiscard]] static qcore::result<vector_path> make_rect(double x,
                                                            double y,
                                                            double width,
                                                            double height);

  [[nodiscard]] bool empty() const noexcept { return segments_.empty(); }
  [[nodiscard]] std::size_t segment_count() const noexcept {
    return segments_.size();
  }
  [[nodiscard]] const std::vector<path_segment>& segments() const noexcept {
    return segments_;
  }

  // Returns the control-point bounding box of the path. Fails on empty path.
  [[nodiscard]] qcore::result<rect2d> compute_bounds() const;

  // Serializes to SVG path `d` attribute syntax (M, L, C, Z).
  [[nodiscard]] std::string to_svg_path_data() const;

 private:
  std::vector<path_segment> segments_;
};

}  // namespace qcore::vector
