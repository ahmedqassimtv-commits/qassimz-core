// qcore::audio sample format conversion (audio Stage A).
//
// Two functions and no state: the integer format and the float format are
// related by one power-of-two scale, and every rounding or clipping decision
// that scale needs is made here, once, so a caller cannot make a different one.
#include "qcore/audio/sample.hpp"

#include <cmath>
#include <limits>

namespace qcore::audio {
namespace {

// The two ends of the s16 range as scaled floats. +32767 is one step below
// +32768, so the top of the range is reached by clipping at the top of the
// multiplier rather than by scaling 32767 into it.
constexpr float kS16Max = 32767.0F;
constexpr float kS16Min = -32768.0F;

}  // namespace

float s16_to_f32(std::int16_t sample) noexcept {
  return static_cast<float>(sample) / kS16FullScale;
}

std::int16_t f32_to_s16(float sample) noexcept {
  // NaN first: every comparison below is false for it, and casting it to an
  // integer is undefined behaviour rather than a wrong number.
  if (std::isnan(sample)) {
    return 0;
  }
  const float scaled = sample * kS16FullScale;
  // Both clips are on the scaled value, so +infinity lands on the top of the
  // range and -infinity on the bottom without a separate branch.
  if (!(scaled < kS16Max)) {
    return 32767;
  }
  if (!(scaled > kS16Min)) {
    return -32768;
  }
  // Inside the range, so the product fits an s16 and lround's long fits too.
  return static_cast<std::int16_t>(std::lround(scaled));
}

}  // namespace qcore::audio
