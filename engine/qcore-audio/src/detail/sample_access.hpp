// Internal helper: one sample of any v1 format, read as a normalised float.
//
// Precondition: the buffer passed validate(), so its format is one of the two
// and its data is aligned for that format. This is the unchecked path the mix
// bus and the meter walk; the checked one is qcore::audio::sample_at().
// Not a public header; nothing outside engine/qcore-audio includes it.
#pragma once

#include <cstddef>
#include <cstdint>

#include "qcore/audio/buffer.hpp"
#include "qcore/audio/sample.hpp"

namespace qcore::audio::detail {

[[nodiscard]] inline float read_sample(const audio_buffer& buffer,
                                       std::size_t index) noexcept {
  if (buffer.format == sample_format::f32) {
    return static_cast<const float*>(buffer.data)[index];
  }
  return s16_to_f32(static_cast<const std::int16_t*>(buffer.data)[index]);
}

}  // namespace qcore::audio::detail
