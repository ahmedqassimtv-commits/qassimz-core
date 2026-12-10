// qcore::audio buffer and block validation, and the checked sample accessor
// (audio Stage A).
#include "qcore/audio/buffer.hpp"

#include <cstdint>
#include <limits>
#include <string>
#include <utility>

#include "detail/error_util.hpp"
#include "detail/sample_access.hpp"

namespace qcore::audio {
namespace {

[[nodiscard]] result<void> buffer_refused(int code, std::string message) {
  return result<void>::err(detail::audio_error(code, std::move(message)));
}

[[nodiscard]] std::string describe_unsigned(std::uint32_t value) {
  return std::to_string(value);
}

}  // namespace

result<void> validate(const audio_buffer& buffer) {
  if (buffer.sample_rate < kMinSampleRate || buffer.sample_rate > kMaxSampleRate) {
    return buffer_refused(errors::kAudioInvalidSampleRate,
                          "sample rate " + describe_unsigned(buffer.sample_rate) +
                              " is outside " + describe_unsigned(kMinSampleRate) + "-" +
                              describe_unsigned(kMaxSampleRate) + " Hz");
  }
  const std::uint8_t channels = channel_count(buffer.layout);
  if (channels == 0U) {
    return buffer_refused(
        errors::kAudioInvalidChannelLayout,
        "unknown channel layout: " +
            std::to_string(static_cast<std::uint32_t>(buffer.layout)));
  }
  const std::uint32_t sample_bytes = bytes_per_sample(buffer.format);
  if (sample_bytes == 0U) {
    return buffer_refused(
        errors::kAudioUnsupportedSampleFormat,
        "unknown sample format: " +
            std::to_string(static_cast<std::uint32_t>(buffer.format)));
  }
  if (buffer.frames <= 0) {
    return buffer_refused(errors::kAudioBufferShapeMismatch,
                          "frames must be positive: " + std::to_string(buffer.frames));
  }
  // frames * channels, refusing an overflow rather than wrapping it: the
  // product is what sample_count is compared against, so a wrapped product
  // would validate a buffer that is smaller than it claims.
  const auto frames = static_cast<std::uint64_t>(buffer.frames);
  const auto channel_scale = static_cast<std::uint64_t>(channels);
  const std::uint64_t required = frames * channel_scale;
  if (required / channel_scale != frames) {
    return buffer_refused(errors::kAudioBufferShapeMismatch,
                          "frame count " + std::to_string(buffer.frames) + " overflows at " +
                              std::to_string(static_cast<std::uint32_t>(channels)) +
                              " channels");
  }
  if (static_cast<std::uint64_t>(buffer.sample_count) != required) {
    return buffer_refused(
        errors::kAudioBufferShapeMismatch,
        "sample_count " + std::to_string(buffer.sample_count) +
            " is not frames times channels " + std::to_string(required) + " (" +
            std::to_string(buffer.frames) + " frames of " +
            std::to_string(static_cast<std::uint32_t>(channels)) + " channels)");
  }
  if (buffer.data == nullptr) {
    return buffer_refused(errors::kAudioBufferShapeMismatch,
                          "buffer data is null: " + std::to_string(buffer.frames) +
                              " frames of " +
                              std::to_string(static_cast<std::uint32_t>(channels)) +
                              " channels");
  }
  if (reinterpret_cast<std::uintptr_t>(buffer.data) % sample_bytes != 0U) {
    return buffer_refused(errors::kAudioBufferMisaligned,
                          "data is not aligned for " + std::to_string(sample_bytes) +
                              "-byte samples");
  }
  return result<void>::ok();
}

result<std::int64_t> end_frame(const audio_block& block) {
  // Only the top can overflow: frames is positive once the buffer validates, so
  // adding it to a negative start moves toward zero.
  if (block.buffer.frames > 0 &&
      block.start_frame > std::numeric_limits<std::int64_t>::max() - block.buffer.frames) {
    return result<std::int64_t>::err(detail::audio_error(
        errors::kAudioBlockOverflow,
        "block start " + std::to_string(block.start_frame) + " plus " +
            std::to_string(block.buffer.frames) + " frames overflows the 64-bit frame range"));
  }
  return result<std::int64_t>::ok(block.start_frame + block.buffer.frames);
}

result<void> validate(const audio_block& block) {
  const auto checked = validate(block.buffer);
  if (!checked.has_value()) {
    return checked;
  }
  const auto end = end_frame(block);
  if (!end.has_value()) {
    return result<void>::err(end.error());
  }
  return result<void>::ok();
}

result<float> sample_at(const audio_buffer& buffer, std::int64_t frame,
                        std::uint8_t channel) {
  const auto checked = validate(buffer);
  if (!checked.has_value()) {
    return result<float>::err(checked.error());
  }
  const std::uint8_t channels = channel_count(buffer.layout);
  if (frame < 0 || frame >= buffer.frames || channel >= channels) {
    return result<float>::err(detail::audio_error(
        errors::kAudioSampleIndexOutOfRange,
        "sample (" + std::to_string(frame) + ", " +
            std::to_string(static_cast<std::uint32_t>(channel)) + ") is outside " +
            std::to_string(buffer.frames) + " frames of " +
            std::to_string(static_cast<std::uint32_t>(channels)) + " channels"));
  }
  const auto index = (static_cast<std::size_t>(frame) * channels) + channel;
  return result<float>::ok(detail::read_sample(buffer, index));
}

}  // namespace qcore::audio
