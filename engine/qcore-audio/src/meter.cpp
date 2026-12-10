// qcore::audio metering path (audio Stage A).
//
// One pass per channel over the buffer, squares accumulated in double, and a
// refusal the moment a sample is not finite: a meter that reports a peak of NaN
// is a meter nothing downstream can act on.
#include "qcore/audio/meter.hpp"

#include <cmath>
#include <string>
#include <utility>

#include "detail/error_util.hpp"
#include "detail/sample_access.hpp"

namespace qcore::audio {
namespace {

constexpr double kDecibelFactor = 20.0;

}  // namespace

result<meter_reading> measure(const audio_buffer& buffer) {
  const auto checked = validate(buffer);
  if (!checked.has_value()) {
    return result<meter_reading>::err(checked.error());
  }
  const std::uint8_t channels = channel_count(buffer.layout);
  if (channels == 0U || static_cast<std::size_t>(channels) > kMaxMeterChannels) {
    return result<meter_reading>::err(detail::audio_error(
        errors::kAudioInvalidChannelLayout,
        "a meter holds up to " + std::to_string(kMaxMeterChannels) +
            " channels and this layout has " +
            std::to_string(static_cast<std::uint32_t>(channels))));
  }
  meter_reading reading{};
  reading.channel_count = channels;
  reading.frames = buffer.frames;
  const auto frames = static_cast<std::size_t>(buffer.frames);
  for (std::uint8_t channel = 0; channel < channels; ++channel) {
    double sum_of_squares = 0.0;
    float peak = 0.0F;
    for (std::size_t frame = 0; frame < frames; ++frame) {
      const float sample = detail::read_sample(buffer, (frame * channels) + channel);
      if (!std::isfinite(sample)) {
        return result<meter_reading>::err(detail::audio_error(
            errors::kAudioNonFiniteSample,
            "sample at frame " + std::to_string(frame) + " channel " +
                std::to_string(static_cast<std::uint32_t>(channel)) + " is not finite"));
      }
      const float magnitude = std::fabs(sample);
      if (magnitude > peak) {
        peak = magnitude;
      }
      const auto wide = static_cast<double>(sample);
      sum_of_squares += wide * wide;
    }
    const auto mean_square = sum_of_squares / static_cast<double>(frames);
    reading.channels[channel] = channel_meter{peak, static_cast<float>(std::sqrt(mean_square))};
  }
  return result<meter_reading>::ok(reading);
}

float db_from_linear(float linear) noexcept {
  if (!(linear > 0.0F)) {
    return kSilenceDb;
  }
  return static_cast<float>(kDecibelFactor * std::log10(static_cast<double>(linear)));
}

}  // namespace qcore::audio
