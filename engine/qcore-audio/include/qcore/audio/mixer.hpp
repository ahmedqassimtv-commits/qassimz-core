// qcore::audio::mixer — the mix bus: N inputs, each with a linear gain, summed
// into one destination buffer (audio Stage A).
//
// The bus is f32 and it does not clamp. Both are decisions, not omissions:
//
// - f32, because a bus that sums integer samples has to define an accumulator
//   width and a rounding rule, and a caller who cannot see those numbers gets a
//   result that is quietly wrong. An integer buffer is refused with
//   kAudioUnsupportedSampleFormat; the caller converts it first, in the open.
// - no clamp, because a bus value past full scale is information. Four tracks
//   at 0.5 each are 2.0 at the bus, and an output stage that clamps at the
//   speaker is the only place that decision belongs. A clamp here would hide
//   the overdrive from the meter that is supposed to show it.
//
// The destination is written, not accumulated: mix() sets it to the sum of the
// inputs, so calling it twice does not double a signal. With no inputs it is
// silence, which is the one behaviour that makes a stale buffer impossible.
#pragma once

#include <cstddef>
#include <span>

#include "qcore/audio/buffer.hpp"
#include "qcore/audio/errors.hpp"
#include "qcore/result.hpp"

namespace qcore::audio {

// One input of a mix: the buffer and the linear gain applied to it.
struct mix_input {
  const audio_buffer* buffer = nullptr;
  float gain = 1.0F;
};

// destination = sum over inputs of (buffer * gain).
//
// Every input is checked before any sample is written, so a refused mix leaves
// the destination exactly as it was: a half-mixed buffer would be worse than no
// mix at all. A refusal names the input by index in its message.
//
// Refused with kInvalidArgument for a null input buffer, and otherwise with the
// first of: the destination's own validate() result; kAudioUnsupportedSampleFormat
// when the destination or any input is not f32; kAudioBufferShapeMismatch,
// kAudioBufferMisaligned or another validate() code from an input;
// kAudioLayoutMismatch, kAudioFrameCountMismatch, kAudioSampleRateMismatch when an
// input's layout, frame count or rate differs from the destination's;
// kAudioGainOutOfRange when a gain is negative or not finite.
[[nodiscard]] result<void> mix(audio_buffer& destination, std::span<const mix_input> inputs);

}  // namespace qcore::audio
