#include "qcore/codec/stream.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

#include "qcore/error.hpp"

namespace qcore::codec {
namespace {

[[nodiscard]] result<void> invalid(std::string message) {
  return result<void>::err(
      qcore::make_error(qcore::errors::kInvalidArgument, std::move(message),
                        "qcore.codec"));
}

[[nodiscard]] bool has_nonnegative_duration(
    const std::optional<std::int64_t>& duration) {
  return !duration.has_value() || *duration >= 0;
}

}  // namespace

result<void> validate(const media_descriptor& media) {
  if (media.container_name.empty()) {
    return invalid("container name must not be empty");
  }
  if (!has_nonnegative_duration(media.duration_ticks)) {
    return invalid("media duration must not be negative");
  }
  if (media.streams.empty()) {
    return invalid("media must contain at least one stream");
  }

  for (std::size_t i = 0; i < media.streams.size(); ++i) {
    const auto& stream = media.streams[i];
    if (stream.codec_name.empty()) {
      return invalid("stream codec name must not be empty");
    }
    if (stream.time_base.num <= 0 || stream.time_base.den <= 0) {
      return invalid("stream time base must have positive numerator and denominator");
    }
    if (!has_nonnegative_duration(stream.duration_units)) {
      return invalid("stream duration units must not be negative");
    }
    for (std::size_t j = 0; j < i; ++j) {
      if (media.streams[j].stream_index == stream.stream_index) {
        return invalid("stream indices must be unique");
      }
    }

    switch (stream.kind) {
      case stream_kind::video: {
        const auto* video = std::get_if<video_stream_info>(&stream.details);
        if (video == nullptr) {
          return invalid("video stream is missing video details");
        }
        if (video->width == 0 || video->height == 0 ||
            video->frame_rate_num <= 0 || video->frame_rate_den <= 0 ||
            video->pixel_format_name.empty()) {
          return invalid("video stream dimensions, frame rate and pixel format must be valid");
        }
        break;
      }
      case stream_kind::audio: {
        const auto* audio = std::get_if<audio_stream_info>(&stream.details);
        if (audio == nullptr) {
          return invalid("audio stream is missing audio details");
        }
        if (audio->sample_rate < 8000 || audio->sample_rate > 384000 ||
            audio->channel_count == 0 || audio->channel_count > 64 ||
            audio->channel_layout_name.empty()) {
          return invalid("audio stream sample rate, channel count or layout is invalid");
        }
        break;
      }
      case stream_kind::subtitle:
      case stream_kind::data:
        if (!std::holds_alternative<std::monostate>(stream.details)) {
          return invalid("non-audio/video stream must not carry audio/video details");
        }
        break;
      default:
        return invalid("stream kind is not recognised");
    }
  }
  return result<void>::ok();
}

}  // namespace qcore::codec
