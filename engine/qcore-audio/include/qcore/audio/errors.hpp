// qcore::audio::errors — the audio engine's error codes (block 12001-12099,
// category "qcore.audio"). Pure C++20 public header: no platform header, no
// codec, no device, no file I/O.
//
// A code is allocated once and never renumbered; match on category and code
// together. The block is declared in the table in docs/ENGINE_API.md section 2
// and in the manifest of .github/scripts/check_error_code_blocks.py, which is
// what makes it a partition rather than a claim.
//
// Two failures use the common codes in qcore/error.hpp instead of a number
// here, because they are caller mistakes rather than module states: a
// mix_input whose buffer pointer is null is kInvalidArgument, and a gain that
// is not finite is a module state, so it does have its own code below.
#pragma once

namespace qcore::audio::errors {

// The category string every qcore::audio error carries.
inline constexpr const char* kCategory = "qcore.audio";

// A buffer whose sample_rate is outside kMinSampleRate..kMaxSampleRate, or
// that names no rate at all.
inline constexpr int kAudioInvalidSampleRate = 12001;

// A channel_layout value that is not one of the four the engine knows, so the
// channel count of the buffer is undefined.
inline constexpr int kAudioInvalidChannelLayout = 12002;

// A sample_format value that is not one of the two the engine knows, or a
// stage that requires f32 handed a buffer in another format (the mix bus).
inline constexpr int kAudioUnsupportedSampleFormat = 12003;

// A buffer whose numbers do not describe its memory: zero or negative frames,
// a frame count whose sample product overflows, a sample_count that is not
// frames times channels, or no data pointer.
inline constexpr int kAudioBufferShapeMismatch = 12004;

// A data pointer that is not aligned for the buffer's sample size. Reading a
// float through a misaligned pointer is undefined on some targets, and a
// producer that hands over a byte-offset slice hits this.
inline constexpr int kAudioBufferMisaligned = 12005;

// Two buffers in one mix whose channel layouts differ. Mixing mono into stereo
// is a channel-map decision, not something to guess at.
inline constexpr int kAudioLayoutMismatch = 12006;

// Two buffers in one mix with different frame counts. A bus is sample-aligned
// or it is not a bus.
inline constexpr int kAudioFrameCountMismatch = 12007;

// Two buffers in one mix with different sample rates. Resampling is a later
// stage; a mix refuses rather than adding samples of different durations.
inline constexpr int kAudioSampleRateMismatch = 12008;

// A mix gain that is negative, infinite or NaN. Negative gain is a phase
// inversion dressed as a mistake; a caller that wants one writes it into the
// source, where it can be seen.
inline constexpr int kAudioGainOutOfRange = 12009;

// A sample that is NaN or infinite, found by the meter. The meter is where a
// broken upstream stage shows up first, so it names the frame and channel
// instead of reporting a meaningless peak.
inline constexpr int kAudioNonFiniteSample = 12010;

// sample_at() asked for a frame or channel the buffer does not hold.
inline constexpr int kAudioSampleIndexOutOfRange = 12011;

// An audio_block whose start_frame plus its frame count does not fit in
// int64. The block itself may start at any position, including a negative one
// before zero, because a block is a window on a stream and not an index into
// an array.
inline constexpr int kAudioBlockOverflow = 12012;

}  // namespace qcore::audio::errors
