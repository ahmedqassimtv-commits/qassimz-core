// qcore::interchange::model — integer-tick timeline document model and
// explicit loss/drop reporting (ORDER 64 Stages 9-12).
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "qcore/media/time.hpp"

namespace qcore::interchange {

// The tick base moved to engine/qcore-media (ORDER 65 item 1): there is one
// definition in the tree now, qcore::media::kTicksPerSecond, and this is a
// using-declaration for the old name so every caller here compiles unchanged.
// This module migrates onto the qcore-project model and its media types in
// ORDER 65 item 4, which removes the rest of the local time arithmetic below.
using qcore::media::kTicksPerSecond;

struct rational_rate {
  std::int64_t num = 24;
  std::int64_t den = 1;

  bool operator==(const rational_rate& other) const = default;
};

// Frames to ticks. This module keeps its own rate type and hands the
// arithmetic to qcore::media, which owns the one definition of the tick base:
// the conversion is exact for a long timeline and refuses, rather than
// returning a plausible tick, when the count does not fit in int64 or the rate
// has no meaning.
[[nodiscard]] inline qcore::result<std::int64_t> frames_to_ticks(
    std::int64_t frames, rational_rate rate) {
  return qcore::media::frames_to_ticks(
      frames, qcore::media::rational_rate{rate.num, rate.den});
}

[[nodiscard]] inline std::int64_t ticks_to_frames(std::int64_t ticks,
                                                  rational_rate rate) noexcept {
  if (rate.num <= 0 || rate.den <= 0) {
    return 0;
  }
  const std::int64_t ticks_per_frame = (kTicksPerSecond * rate.den) / rate.num;
  if (ticks_per_frame <= 0) {
    return 0;
  }
  return ticks / ticks_per_frame;
}

struct media_ref {
  std::string id;
  std::string name;
  std::string path;
  std::int64_t duration_ticks = 0;

  bool operator==(const media_ref& other) const = default;
};

struct effect_param_ref {
  std::string name;
  double value = 0.0;

  bool operator==(const effect_param_ref& other) const = default;
};

struct effect_ref {
  std::string id;
  std::string name;
  bool enabled = true;
  std::vector<effect_param_ref> numeric_params;

  bool operator==(const effect_ref& other) const = default;
};

struct marker {
  std::string name;
  std::int64_t position_ticks = 0;
  std::int64_t duration_ticks = 0;
  std::string comment;

  bool operator==(const marker& other) const = default;
};

struct transition_ref {
  std::string name;
  std::int64_t start_ticks = 0;
  std::int64_t duration_ticks = 0;

  bool operator==(const transition_ref& other) const = default;
};

struct clip_item {
  std::string id;
  std::string name;
  std::string media_id;
  std::int64_t start_ticks = 0;
  std::int64_t end_ticks = 0;
  std::int64_t in_ticks = 0;
  std::int64_t out_ticks = 0;
  std::vector<effect_ref> effects;
  // Optional serialized qcore-color JSON preset attached to this clip (e.g.
  // mapped from Premiere Lumetri Color or authored natively in .qdproj).
  std::string color_preset_json;

  bool operator==(const clip_item& other) const = default;
};

enum class track_kind : std::uint8_t {
  video = 0,
  audio = 1,
};

struct track {
  track_kind kind = track_kind::video;
  std::uint32_t index = 0;
  std::string name;
  std::vector<clip_item> clips;
  std::vector<transition_ref> transitions;
  std::string id;

  bool operator==(const track& other) const = default;
};

struct sequence {
  std::string id;
  std::string name;
  rational_rate fps{24, 1};
  std::int64_t duration_ticks = 0;
  std::vector<track> tracks;
  std::vector<marker> markers;

  bool operator==(const sequence& other) const = default;
};

struct bin {
  std::string id;
  std::string name;
  std::vector<std::string> item_ids;

  bool operator==(const bin& other) const = default;
};

struct import_finding {
  std::string kind;
  std::string location;
  std::string detail;

  bool operator==(const import_finding& other) const = default;
};

struct import_report {
  std::size_t understood_count = 0;
  std::vector<import_finding> dropped;

  void record_understood() noexcept { understood_count += 1; }
  void record_dropped(import_finding finding) {
    dropped.push_back(std::move(finding));
  }
};

struct timeline_project {
  std::string name;
  std::string source_format;
  std::string source_version;
  std::vector<bin> bins;
  std::vector<media_ref> media;
  std::vector<sequence> sequences;
  std::vector<std::string> lut_paths;
  // Project-level serialized qcore-color JSON presets stored in .qdproj.
  std::vector<std::string> color_presets_json;
  // When loaded from a .prproj file, retains the original uncompressed XML so
  // write_prproj() can apply edits in-place without losing opaque Premiere
  // classes or base64 blobs.
  std::string preserved_prproj_xml;
  import_report report;
};

}  // namespace qcore::interchange
