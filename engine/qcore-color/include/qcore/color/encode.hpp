// qcore::color::encode — real still-image encoder paths backed by
// qcore-image (ORDER 64 Stage 6).
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "qcore/color/colour_space.hpp"
#include "qcore/color/evaluator.hpp"
#include "qcore/color/preset.hpp"
#include "qcore/result.hpp"

namespace qcore::color {

struct encoded_output {
  std::string format;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t bit_depth = 0;
  working_space space = working_space::rec709;
  std::vector<std::uint8_t> bytes;
};

[[nodiscard]] qcore::result<encoded_output> encode_output(
    const linear_image& image, const output_descriptor& descriptor);

}  // namespace qcore::color
