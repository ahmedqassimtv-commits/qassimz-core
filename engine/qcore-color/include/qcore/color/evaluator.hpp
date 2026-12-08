// qcore::color::evaluator — deterministic linear-light f32 effect chain
// evaluator (ORDER 64 Stage 5).
//
// No inter-stage clamping: out-of-range highlights and negative gamut
// excursions stay float32 through the entire chain until output encoding.
#pragma once

#include <cstdint>
#include <vector>

#include "qcore/color/colour_space.hpp"
#include "qcore/color/preset.hpp"
#include "qcore/image/document.hpp"
#include "qcore/result.hpp"

namespace qcore::color {

struct linear_image {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  working_space space = working_space::rec709;
  // Straight-alpha linear-light RGBA floats, size = width * height * 4.
  std::vector<float> rgba;

  [[nodiscard]] bool valid() const noexcept;
};

[[nodiscard]] qcore::result<linear_image> linear_image_from_document(
    const qcore::image::image_document& doc, working_space space);

[[nodiscard]] qcore::result<linear_image> evaluate_preset(
    const linear_image& input, const preset& p);

}  // namespace qcore::color
