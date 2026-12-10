// qcore::audio::meter — the metering path: per-channel peak and RMS over one
// buffer, and the linear-to-decibel conversion the display uses (audio Stage A).
//
// Peak and RMS are measured on the same samples in the same pass, per channel,
// with the squares accumulated in double. Float accumulation of a long block
// loses the low bits of every small sample to the ones already summed, which is
// exactly the error an RMS meter must not have.
//
// A non-finite sample is refused (kAudioNonFiniteSample) rather than skipped.
// The meter is where a broken upstream stage shows up first, and a peak of NaN
// that compares false against every threshold is the quietest possible failure.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

#include "qcore/audio/buffer.hpp"
#include "qcore/audio/errors.hpp"
#include "qcore/result.hpp"

namespace qcore::audio {

// One channel's measurements over the whole buffer. Linear, not decibels:
// the conversion is db_from_linear() at the edge, so nothing inside the engine
// has to remember a floor value.
struct channel_meter {
  float peak = 0.0F;
  float rms = 0.0F;

  bool operator==(const channel_meter& other) const = default;
};

// The widest layout the meter holds, which is surround_7_1's eight channels.
// A reading is a value, not a container that allocates: a meter runs on the
// audio thread and must not.
inline constexpr std::size_t kMaxMeterChannels = 8;

struct meter_reading {
  std::array<channel_meter, kMaxMeterChannels> channels{};
  std::uint8_t channel_count = 0;
  std::int64_t frames = 0;
};

// The floor the display shows instead of negative infinity: -144 dB, the
// bottom of 24-bit dynamic range and the value db_from_linear() returns for
// silence.
inline constexpr float kSilenceDb = -144.0F;

// Peak and RMS of every channel in the buffer. The buffer is validated first;
// kAudioNonFiniteSample names the frame and channel of the first NaN or
// infinity found. A buffer whose layout has more channels than
// kMaxMeterChannels is kAudioInvalidChannelLayout.
[[nodiscard]] result<meter_reading> measure(const audio_buffer& buffer);

// 20 * log10(linear), and kSilenceDb for zero or a negative value, so a caller
// never formats -infinity into a label.
[[nodiscard]] float db_from_linear(float linear) noexcept;

}  // namespace qcore::audio
