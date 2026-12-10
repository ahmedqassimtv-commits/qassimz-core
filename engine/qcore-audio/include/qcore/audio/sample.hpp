// qcore::audio::sample — the two sample formats the engine carries, the bytes
// per sample, and the one conversion pair between them (audio Stage A).
//
// f32 is 32-bit IEEE-754 and is the format every internal stage works in: the
// mix bus, the meter and anything that accumulates. s16 is signed 16-bit
// integer and is what a file or a device hands over; it is converted at the
// edge, in both directions, by the pair below.
//
// The scale is the one the two directions share, and it is stated once here so
// no caller invents its own: a float sample is normalised to [-1, 1], where
// +1.0 is full scale, and an integer sample is divided by 32768 (not 32767).
// Dividing by 32767 would make -32768 come back as -1.0000305, which does not
// fit the range it came from; dividing by 32768 makes -32768 exactly -1.0 and
// leaves +32767 one step short of +1.0, which is the asymmetry the format
// actually has.
#pragma once

#include <cstdint>

namespace qcore::audio {

// The v1 sample formats.
enum class sample_format : std::uint8_t {
  f32 = 0,
  s16 = 1,
};

// Bytes per sample: 4 for f32, 2 for s16, 0 for a value that is not one of
// the v1 formats.
[[nodiscard]] constexpr std::uint32_t bytes_per_sample(sample_format format) noexcept {
  switch (format) {
    case sample_format::f32:
      return 4U;
    case sample_format::s16:
      return 2U;
    default:
      return 0U;
  }
}

// The divisor that turns an s16 sample into a normalised float, and the
// multiplier that turns one back. 32768, and see the note at the top.
inline constexpr float kS16FullScale = 32768.0F;

// An integer sample as a normalised float: sample / 32768. Total, and exact
// for every s16 value because 32768 is a power of two.
[[nodiscard]] float s16_to_f32(std::int16_t sample) noexcept;

// A normalised float as an integer sample: sample * 32768, rounded half away
// from zero, then clipped. Values at or past +1.0 become 32767 and values at
// or past -1.0 become -32768, so full scale is reachable in both directions
// and nothing wraps. A non-finite input cannot be converted without undefined
// behaviour, so it is defined here instead: NaN becomes 0, +infinity becomes
// 32767 and -infinity becomes -32768.
[[nodiscard]] std::int16_t f32_to_s16(float sample) noexcept;

}  // namespace qcore::audio
