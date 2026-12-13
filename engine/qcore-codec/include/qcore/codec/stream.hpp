// qcore::codec stream metadata: the stable QCore-owned description produced
// by a container probe, independent of any codec library (codec Stage A).
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "qcore/result.hpp"

namespace qcore::codec {

enum class stream_kind : std::uint8_t { video, audio, subtitle, data };

struct rational_time_base {
  std::int64_t num = 1;
  std::int64_t den = 1;
  bool operator==(const rational_time_base&) const = default;
};

struct video_stream_info {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::int64_t frame_rate_num = 0;
  std::int64_t frame_rate_den = 1;
  std::string pixel_format_name;
  bool variable_frame_rate = false;
  bool operator==(const video_stream_info&) const = default;
};

struct audio_stream_info {
  std::uint32_t sample_rate = 0;
  std::uint32_t channel_count = 0;
  std::string channel_layout_name;
  bool operator==(const audio_stream_info&) const = default;
};

using stream_details =
    std::variant<std::monostate, video_stream_info, audio_stream_info>;

struct stream_descriptor {
  std::uint32_t stream_index = 0;
  stream_kind kind = stream_kind::data;
  std::string codec_name;
  rational_time_base time_base;
  // Duration measured in this stream's time_base units (not project ticks).
  std::optional<std::int64_t> duration_units;
  stream_details details;
  bool operator==(const stream_descriptor&) const = default;
};

struct media_descriptor {
  std::string container_name;
  // Container duration in QCore project ticks; absent when not known.
  std::optional<std::int64_t> duration_ticks;
  std::vector<stream_descriptor> streams;
  bool operator==(const media_descriptor&) const = default;
};

// Validates untrusted demuxer metadata before it enters the project or decode
// scheduler. It checks unique stream indices, positive time bases, durations,
// and that each stream kind carries exactly its matching detail structure.
// Pixel-format and channel-layout names are preserved verbatim; interpretation
// belongs to the selected decoder/provider, not this metadata boundary.
[[nodiscard]] result<void> validate(const media_descriptor& media);

}  // namespace qcore::codec
