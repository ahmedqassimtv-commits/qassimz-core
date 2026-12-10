// qcore::audio::buffer — an audio buffer as a described view of memory, and an
// audio block as that view placed on a stream (audio Stage A).
//
// A buffer owns nothing. It describes interleaved sample memory: `frames`
// frames, each carrying channel_count(layout) samples, laid out frame by frame
// and channel by channel inside the frame. `sample_count` is the number of
// samples in the memory the caller handed over, and it must be exactly
// frames * channels, so a descriptor cannot claim more memory than it has.
// Nothing here allocates, converts or copies.
#pragma once

#include <cstddef>
#include <cstdint>

#include "qcore/audio/channel_layout.hpp"
#include "qcore/audio/errors.hpp"
#include "qcore/audio/sample.hpp"
#include "qcore/result.hpp"

namespace qcore::audio {

// The rate range v1 accepts: 8 kHz to 384 kHz inclusive. Below 8 kHz there is
// no speech to carry and above 384 kHz nothing this engine will do with the
// samples justifies the memory; both ends are refused rather than accepted and
// handled badly later.
inline constexpr std::uint32_t kMinSampleRate = 8000;
inline constexpr std::uint32_t kMaxSampleRate = 384000;

// One buffer of interleaved samples. `data` must be aligned for the sample
// size, which validate() checks: a caller that sliced a byte array at an odd
// offset gets an error instead of a misaligned float read.
struct audio_buffer {
  sample_format format = sample_format::f32;
  channel_layout layout = channel_layout::mono;
  std::uint32_t sample_rate = 48000;
  std::int64_t frames = 0;
  void* data = nullptr;
  std::size_t sample_count = 0;
};

// Checks that the descriptor describes readable memory, and returns the first
// reason it does not, in this order: the rate is outside the accepted range
// (kAudioInvalidSampleRate); the layout is unknown (kAudioInvalidChannelLayout);
// the format is unknown (kAudioUnsupportedSampleFormat); frames is not positive,
// frames times channels overflows, sample_count is not frames times channels, or
// data is null (kAudioBufferShapeMismatch); data is not aligned for the sample
// size (kAudioBufferMisaligned). It does not read or write the samples.
[[nodiscard]] result<void> validate(const audio_buffer& buffer);

// One buffer and the frame position it starts at on its stream. A block is a
// window, not an array index, so a negative start_frame is legal: it is the
// tail of a block that began before zero, which is what a mix at the start of a
// sequence produces.
struct audio_block {
  audio_buffer buffer;
  std::int64_t start_frame = 0;
};

// The frame position just past the block: start_frame + frames. Refuses with
// kAudioBlockOverflow when that sum does not fit in int64, rather than
// wrapping a position to the other end of the stream.
[[nodiscard]] result<std::int64_t> end_frame(const audio_block& block);

// validate() on the block's buffer, then end_frame() so an overflowing
// position is refused before anything reads the block.
[[nodiscard]] result<void> validate(const audio_block& block);

// One sample as a normalised float, whichever format the buffer carries. The
// buffer is validated first, so a caller cannot read through a bad descriptor;
// an index outside frames x channels is kAudioSampleIndexOutOfRange.
[[nodiscard]] result<float> sample_at(const audio_buffer& buffer, std::int64_t frame,
                                      std::uint8_t channel);

}  // namespace qcore::audio
