// qcore::audio mix bus (audio Stage A).
//
// Two passes on purpose: every input is checked before a single sample is
// written, so a refused mix leaves the destination exactly as the caller left
// it. The second pass then walks the samples with no branch in it.
#include "qcore/audio/mixer.hpp"

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>

#include "detail/error_util.hpp"

namespace qcore::audio {
namespace {

[[nodiscard]] result<void> mix_refused(int code, std::string message) {
  return result<void>::err(detail::audio_error(code, std::move(message)));
}

[[nodiscard]] std::string input_label(std::size_t index) {
  return "mix input " + std::to_string(index);
}

// Everything one input has to satisfy before the bus may read it. The order is
// the order the message would be read in: is there a buffer at all, is it a
// buffer, is it the format the bus sums, does it line up with the destination,
// is its gain a gain.
[[nodiscard]] result<void> check_input(const audio_buffer& destination,
                                       const mix_input& input, std::size_t index) {
  const std::string label = input_label(index);
  if (input.buffer == nullptr) {
    return result<void>::err(qcore::make_error(qcore::errors::kInvalidArgument,
                                               label + " has no buffer",
                                               errors::kCategory));
  }
  const auto checked = validate(*input.buffer);
  if (!checked.has_value()) {
    return result<void>::err(
        detail::audio_error(checked.error().code, label + ": " + checked.error().message));
  }
  if (input.buffer->format != sample_format::f32) {
    return mix_refused(errors::kAudioUnsupportedSampleFormat,
                       label + " is format " +
                           std::to_string(static_cast<std::uint32_t>(input.buffer->format)) +
                           " and the mix bus sums f32 only");
  }
  if (input.buffer->layout != destination.layout) {
    return mix_refused(errors::kAudioLayoutMismatch,
                       label + " is layout " +
                           std::to_string(static_cast<std::uint32_t>(input.buffer->layout)) +
                           " and the destination is " +
                           std::to_string(static_cast<std::uint32_t>(destination.layout)));
  }
  if (input.buffer->frames != destination.frames) {
    return mix_refused(errors::kAudioFrameCountMismatch,
                       label + " has " + std::to_string(input.buffer->frames) +
                           " frames and the destination has " +
                           std::to_string(destination.frames));
  }
  if (input.buffer->sample_rate != destination.sample_rate) {
    return mix_refused(errors::kAudioSampleRateMismatch,
                       label + " is " + std::to_string(input.buffer->sample_rate) +
                           " Hz and the destination is " +
                           std::to_string(destination.sample_rate) + " Hz");
  }
  if (!std::isfinite(input.gain) || input.gain < 0.0F) {
    return mix_refused(errors::kAudioGainOutOfRange,
                       label + " has gain " + std::to_string(input.gain) +
                           ", which is not a finite value at or above zero");
  }
  return result<void>::ok();
}

}  // namespace

result<void> mix(audio_buffer& destination, std::span<const mix_input> inputs) {
  const auto destination_checked = validate(destination);
  if (!destination_checked.has_value()) {
    return destination_checked;
  }
  if (destination.format != sample_format::f32) {
    return mix_refused(errors::kAudioUnsupportedSampleFormat,
                       "the mix bus sums f32 only and the destination is format " +
                           std::to_string(static_cast<std::uint32_t>(destination.format)));
  }
  for (std::size_t index = 0; index < inputs.size(); ++index) {
    const auto checked = check_input(destination, inputs[index], index);
    if (!checked.has_value()) {
      return checked;
    }
  }
  // Every input validated, so the write below cannot refuse halfway through.
  const auto channels = static_cast<std::size_t>(channel_count(destination.layout));
  const auto total = static_cast<std::size_t>(destination.frames) * channels;
  auto* out = static_cast<float*>(destination.data);
  std::fill(out, out + total, 0.0F);
  for (const mix_input& input : inputs) {
    const auto* in = static_cast<const float*>(input.buffer->data);
    for (std::size_t i = 0; i < total; ++i) {
      out[i] += in[i] * input.gain;
    }
  }
  return result<void>::ok();
}

}  // namespace qcore::audio
