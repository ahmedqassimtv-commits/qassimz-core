// qcore::interchange — OTIO JSON, EDL CMX 3600, and .fcproj readers/writers
// (ORDER 64 Stages 10 & 11).
#include "qcore/interchange/formats.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qcore/interchange/errors.hpp"
#include "qcore/json/json.hpp"

namespace qcore::interchange {
namespace {

using qcore::interchange::errors::make_error;

// ---------------------------------------------------------------------------
// Shared JSON helpers
// ---------------------------------------------------------------------------

[[nodiscard]] const qcore::json::value* find_field(const qcore::json::value& obj,
                                                   std::string_view key) {
  if (!obj.is_object()) {
    return nullptr;
  }
  return obj.find(key);
}

[[nodiscard]] std::string string_field(const qcore::json::value& obj,
                                       std::string_view key,
                                       std::string fallback = {}) {
  const qcore::json::value* field = find_field(obj, key);
  if (field != nullptr && field->is_string()) {
    return field->as_string();
  }
  return fallback;
}

[[nodiscard]] qcore::result<std::int64_t> parse_otio_rational_time_ticks(
    const qcore::json::value& rt_obj, std::string_view location) {
  if (!rt_obj.is_object()) {
    return qcore::result<std::int64_t>::err(make_error(errors::kInvalidTime,
                      "otio: expected RationalTime object at " +
                          std::string(location)));
  }
  const qcore::json::value* val_v = find_field(rt_obj, "value");
  const qcore::json::value* rate_v = find_field(rt_obj, "rate");
  if (val_v == nullptr || !val_v->is_number() || rate_v == nullptr ||
      !rate_v->is_number()) {
    return qcore::result<std::int64_t>::err(make_error(errors::kInvalidTime,
                      "otio: RationalTime missing numeric value/rate at " +
                          std::string(location)));
  }
  const double value = val_v->as_number();
  const double rate = rate_v->as_number();
  if (!std::isfinite(value) || !std::isfinite(rate) || rate <= 0.0) {
    return qcore::result<std::int64_t>::err(make_error(errors::kInvalidTime,
                      "otio: invalid RationalTime value/rate at " +
                          std::string(location)));
  }
  // Common exact rational rates avoid floating-point rounding drift.
  if (std::abs(rate - 23.976) < 0.01) {
    const auto frames = static_cast<std::int64_t>(std::llround(value));
    return frames_to_ticks(frames, rational_rate{24000, 1001});
  }
  if (std::abs(rate - 29.97) < 0.01) {
    const auto frames = static_cast<std::int64_t>(std::llround(value));
    return frames_to_ticks(frames, rational_rate{30000, 1001});
  }
  if (std::abs(rate - 59.94) < 0.01) {
    const auto frames = static_cast<std::int64_t>(std::llround(value));
    return frames_to_ticks(frames, rational_rate{60000, 1001});
  }
  const auto int_rate = static_cast<std::int64_t>(std::llround(rate));
  const auto int_val = static_cast<std::int64_t>(std::llround(value));
  if (int_rate > 0 && std::abs(rate - static_cast<double>(int_rate)) < 1e-6 &&
      std::abs(value - static_cast<double>(int_val)) < 1e-6) {
    return frames_to_ticks(int_val, rational_rate{int_rate, 1});
  }
  // General fallback: convert seconds to integer ticks.
  const double ticks_d = (value / rate) * static_cast<double>(kTicksPerSecond);
  if (!std::isfinite(ticks_d)) {
    return qcore::result<std::int64_t>::err(make_error(errors::kInvalidTime,
                      "otio: RationalTime overflow at " +
                          std::string(location)));
  }
  return qcore::result<std::int64_t>::ok(
      static_cast<std::int64_t>(std::llround(ticks_d)));
}

[[nodiscard]] rational_rate rate_from_otio_double(double rate) noexcept {
  if (!std::isfinite(rate) || rate <= 0.0) {
    return rational_rate{24, 1};
  }
  if (std::abs(rate - 23.976) < 0.01) {
    return rational_rate{24000, 1001};
  }
  if (std::abs(rate - 29.97) < 0.01) {
    return rational_rate{30000, 1001};
  }
  if (std::abs(rate - 59.94) < 0.01) {
    return rational_rate{60000, 1001};
  }
  const auto rounded = static_cast<std::int64_t>(std::llround(rate));
  return rounded > 0 ? rational_rate{rounded, 1} : rational_rate{24, 1};
}

[[nodiscard]] qcore::json::value make_otio_rational_time(
    std::int64_t ticks, rational_rate rate) {
  const std::int64_t frames = ticks_to_frames(ticks, rate);
  const double rate_d =
      (rate.den > 0) ? (static_cast<double>(rate.num) /
                        static_cast<double>(rate.den))
                     : 24.0;
  qcore::json::value::object_type obj;
  obj.emplace_back("OTIO_SCHEMA", qcore::json::value::string("RationalTime.1"));
  obj.emplace_back("value", qcore::json::value::integer(frames));
  obj.emplace_back("rate", qcore::json::value::number(rate_d));
  return qcore::json::value::object(std::move(obj));
}

[[nodiscard]] qcore::json::value make_otio_time_range(
    std::int64_t start_ticks, std::int64_t duration_ticks, rational_rate rate) {
  qcore::json::value::object_type obj;
  obj.emplace_back("OTIO_SCHEMA", qcore::json::value::string("TimeRange.1"));
  obj.emplace_back("start_time", make_otio_rational_time(start_ticks, rate));
  obj.emplace_back("duration", make_otio_rational_time(duration_ticks, rate));
  return qcore::json::value::object(std::move(obj));
}

// ---------------------------------------------------------------------------
// EDL CMX 3600 timecode helpers
// ---------------------------------------------------------------------------

[[nodiscard]] std::string_view trim_sv(std::string_view sv) noexcept {
  while (!sv.empty() &&
         (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' ||
          sv.front() == '\n')) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() &&
         (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' ||
          sv.back() == '\n')) {
    sv.remove_suffix(1);
  }
  return sv;
}

[[nodiscard]] qcore::result<std::int64_t> parse_smpte_timecode_ticks(
    std::string_view tc, rational_rate fps, std::string_view location) {
  // Format: HH:MM:SS:FF or HH:MM:SS;FF
  if (tc.size() != 11 || tc[2] != ':' || tc[5] != ':' ||
      (tc[8] != ':' && tc[8] != ';')) {
    return qcore::result<std::int64_t>::err(make_error(errors::kInvalidTime,
                      "edl: malformed SMPTE timecode '" + std::string(tc) +
                          "' at " + std::string(location)));
  }
  auto parse_2 = [&](std::size_t off) -> qcore::result<std::int64_t> {
    std::int64_t v = 0;
    const char* begin = tc.data() + off;
    const char* end = begin + 2;
    const auto [ptr, ec] = std::from_chars(begin, end, v);
    if (ec != std::errc{} || ptr != end || v < 0) {
      return qcore::result<std::int64_t>::err(make_error(errors::kInvalidTime,
                        "edl: non-numeric SMPTE field in '" + std::string(tc) +
                            "' at " + std::string(location)));
    }
    return qcore::result<std::int64_t>::ok(v);
  };
  const auto hh = parse_2(0);
  const auto mm = parse_2(3);
  const auto ss = parse_2(6);
  const auto ff = parse_2(9);
  if (!hh.has_value()) {
    return qcore::result<std::int64_t>::err(hh.error());
  }
  if (!mm.has_value()) {
    return qcore::result<std::int64_t>::err(mm.error());
  }
  if (!ss.has_value()) {
    return qcore::result<std::int64_t>::err(ss.error());
  }
  if (!ff.has_value()) {
    return qcore::result<std::int64_t>::err(ff.error());
  }
  const std::int64_t nominal_fps =
      (fps.den > 0 && fps.num > 0)
          ? static_cast<std::int64_t>(
                std::llround(static_cast<double>(fps.num) /
                             static_cast<double>(fps.den)))
          : 24;
  if (mm.value() >= 60 || ss.value() >= 60 || ff.value() >= nominal_fps) {
    return qcore::result<std::int64_t>::err(make_error(errors::kInvalidTime,
                      "edl: out-of-range SMPTE timecode '" + std::string(tc) +
                          "' at " + std::string(location)));
  }
  const std::int64_t total_frames =
      ((hh.value() * 3600LL + mm.value() * 60LL + ss.value()) * nominal_fps) +
      ff.value();
  return frames_to_ticks(total_frames, fps);
}

[[nodiscard]] std::string format_smpte_timecode(std::int64_t ticks,
                                                rational_rate fps) {
  const std::int64_t nominal_fps =
      (fps.den > 0 && fps.num > 0)
          ? static_cast<std::int64_t>(
                std::llround(static_cast<double>(fps.num) /
                             static_cast<double>(fps.den)))
          : 24;
  const std::int64_t total_frames = std::max<std::int64_t>(0, ticks_to_frames(ticks, fps));
  const std::int64_t ff = total_frames % nominal_fps;
  const std::int64_t total_sec = total_frames / nominal_fps;
  const std::int64_t ss = total_sec % 60;
  const std::int64_t total_min = total_sec / 60;
  const std::int64_t mm = total_min % 60;
  const std::int64_t hh = total_min / 60;
  char buf[64];
  std::snprintf(buf, sizeof(buf), "%02lld:%02lld:%02lld:%02lld",
                static_cast<long long>(hh), static_cast<long long>(mm),
                static_cast<long long>(ss), static_cast<long long>(ff));
  return std::string(buf);
}

[[nodiscard]] std::vector<std::string_view> split_ws(std::string_view line) {
  std::vector<std::string_view> tokens;
  std::size_t i = 0;
  while (i < line.size()) {
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) {
      ++i;
    }
    const std::size_t start = i;
    while (i < line.size() && line[i] != ' ' && line[i] != '\t') {
      ++i;
    }
    if (i > start) {
      tokens.push_back(line.substr(start, i - start));
    }
  }
  return tokens;
}

[[nodiscard]] bool is_three_digits(std::string_view sv) noexcept {
  return sv.size() == 3 && sv[0] >= '0' && sv[0] <= '9' && sv[1] >= '0' &&
         sv[1] <= '9' && sv[2] >= '0' && sv[2] <= '9';
}

// Known color effect IDs that map directly into qcore-color.
[[nodiscard]] bool is_known_fcproj_effect(std::string_view id) noexcept {
  return id == "exposure" || id == "contrast" || id == "white_balance" ||
         id == "saturation" || id == "vibrance" || id == "color_wheels" ||
         id == "curves" || id == "hsl_qualifiers" || id == "film_grain" ||
         id == "vignette" || id == "lut";
}

}  // namespace

// ===========================================================================
// OpenTimelineIO JSON (Stage 10)
// ===========================================================================

qcore::result<timeline_project> read_otio(std::string_view json) {
  const auto parsed =
      qcore::json::parse(std::string(json), qcore::json::parse_options{.allow_arrays = true});
  if (!parsed.has_value()) {
    return qcore::result<timeline_project>::err(make_error(errors::kMalformedJson,
                      "otio: " + parsed.error().message));
  }
  const qcore::json::value& root = parsed.value();
  if (!root.is_object()) {
    return qcore::result<timeline_project>::err(make_error(errors::kMalformedJson,
                      "otio: root document must be a JSON object"));
  }
  const std::string schema = string_field(root, "OTIO_SCHEMA");
  if (schema.rfind("Timeline.", 0) != 0) {
    return qcore::result<timeline_project>::err(make_error(errors::kMissingField,
                      "otio: root OTIO_SCHEMA must start with 'Timeline.', got '" +
                          schema + "'"));
  }

  timeline_project project;
  project.source_format = "otio";
  project.source_version = schema;
  project.name = string_field(root, "name", "Untitled OTIO Timeline");
  project.report.record_understood();

  sequence seq;
  seq.id = "otio-seq-1";
  seq.name = project.name;
  seq.fps = rational_rate{24, 1};

  if (const qcore::json::value* gs = find_field(root, "global_start_time");
      gs != nullptr && gs->is_object()) {
    if (const qcore::json::value* rate_v = find_field(*gs, "rate");
        rate_v != nullptr && rate_v->is_number()) {
      seq.fps = rate_from_otio_double(rate_v->as_number());
    }
  }

  const qcore::json::value* tracks_stack = find_field(root, "tracks");
  if (tracks_stack == nullptr || !tracks_stack->is_object()) {
    return qcore::result<timeline_project>::err(make_error(errors::kMissingField,
                      "otio: Timeline missing 'tracks' Stack object"));
  }
  const qcore::json::value* track_children = find_field(*tracks_stack, "children");
  if (track_children == nullptr || !track_children->is_array()) {
    return qcore::result<timeline_project>::err(make_error(errors::kMissingField,
                      "otio: tracks Stack missing 'children' array"));
  }

  std::uint32_t video_idx = 0;
  std::uint32_t audio_idx = 0;
  std::size_t media_counter = 0;
  std::size_t clip_counter = 0;

  for (std::size_t ti = 0; ti < track_children->as_array().size(); ++ti) {
    const qcore::json::value& t_obj = track_children->as_array()[ti];
    if (!t_obj.is_object()) {
      continue;
    }
    const std::string t_schema = string_field(t_obj, "OTIO_SCHEMA");
    if (t_schema.rfind("Track.", 0) != 0) {
      project.report.record_dropped(import_finding{
          .kind = "otio_unsupported_schema",
          .location = "tracks.children[" + std::to_string(ti) + "]",
          .detail = "unsupported OTIO schema '" + t_schema + "' in track stack",
      });
      continue;
    }

    track trk;
    const std::string kind_str = string_field(t_obj, "kind", "Video");
    if (kind_str == "Audio") {
      trk.kind = track_kind::audio;
      trk.index = audio_idx++;
    } else {
      trk.kind = track_kind::video;
      trk.index = video_idx++;
    }
    trk.name = string_field(t_obj, "name",
                            (trk.kind == track_kind::audio ? "A" : "V") +
                                std::to_string(trk.index + 1));
    project.report.record_understood();

    // Track-level markers
    if (const qcore::json::value* markers_v = find_field(t_obj, "markers");
        markers_v != nullptr && markers_v->is_array()) {
      for (const qcore::json::value& m_obj : markers_v->as_array()) {
        if (!m_obj.is_object()) {
          continue;
        }
        marker mk;
        mk.name = string_field(m_obj, "name");
        mk.comment = string_field(m_obj, "comment");
        if (const qcore::json::value* mr = find_field(m_obj, "marked_range");
            mr != nullptr && mr->is_object()) {
          if (const qcore::json::value* st = find_field(*mr, "start_time");
              st != nullptr) {
            const auto ticks = parse_otio_rational_time_ticks(*st, "marker.start_time");
            if (ticks.has_value()) {
              mk.position_ticks = ticks.value();
            }
          }
          if (const qcore::json::value* dur = find_field(*mr, "duration");
              dur != nullptr) {
            const auto ticks = parse_otio_rational_time_ticks(*dur, "marker.duration");
            if (ticks.has_value()) {
              mk.duration_ticks = ticks.value();
            }
          }
        }
        seq.markers.push_back(std::move(mk));
        project.report.record_understood();
      }
    }

    std::int64_t cursor_ticks = 0;
    const qcore::json::value* items = find_field(t_obj, "children");
    if (items != nullptr && items->is_array()) {
      for (std::size_t ii = 0; ii < items->as_array().size(); ++ii) {
        const qcore::json::value& item = items->as_array()[ii];
        if (!item.is_object()) {
          continue;
        }
        const std::string item_schema = string_field(item, "OTIO_SCHEMA");
        const std::string item_loc =
            "tracks[" + std::to_string(ti) + "].children[" + std::to_string(ii) + "]";

        if (item_schema.rfind("Gap.", 0) == 0) {
          const qcore::json::value* sr = find_field(item, "source_range");
          if (sr != nullptr && sr->is_object()) {
            const qcore::json::value* dur = find_field(*sr, "duration");
            if (dur != nullptr) {
              const auto dur_ticks =
                  parse_otio_rational_time_ticks(*dur, item_loc + ".duration");
              if (!dur_ticks.has_value()) {
                return qcore::result<timeline_project>::err(dur_ticks.error());
              }
              cursor_ticks += dur_ticks.value();
              project.report.record_understood();
            }
          }
          continue;
        }

        if (item_schema.rfind("Transition.", 0) == 0) {
          transition_ref tr;
          tr.name = string_field(item, "name", "Transition");
          std::int64_t in_off = 0;
          std::int64_t out_off = 0;
          if (const qcore::json::value* in_v = find_field(item, "in_offset");
              in_v != nullptr) {
            const auto t = parse_otio_rational_time_ticks(*in_v, item_loc + ".in_offset");
            if (t.has_value()) {
              in_off = t.value();
            }
          }
          if (const qcore::json::value* out_v = find_field(item, "out_offset");
              out_v != nullptr) {
            const auto t = parse_otio_rational_time_ticks(*out_v, item_loc + ".out_offset");
            if (t.has_value()) {
              out_off = t.value();
            }
          }
          tr.start_ticks = std::max<std::int64_t>(0, cursor_ticks - in_off);
          tr.duration_ticks = in_off + out_off;
          trk.transitions.push_back(std::move(tr));
          project.report.record_understood();
          continue;
        }

        if (item_schema.rfind("Clip.", 0) == 0) {
          const qcore::json::value* sr = find_field(item, "source_range");
          if (sr == nullptr || !sr->is_object()) {
            return qcore::result<timeline_project>::err(make_error(errors::kMissingField,
                              "otio: Clip missing source_range at " + item_loc));
          }
          const qcore::json::value* st_v = find_field(*sr, "start_time");
          const qcore::json::value* dur_v = find_field(*sr, "duration");
          if (st_v == nullptr || dur_v == nullptr) {
            return qcore::result<timeline_project>::err(make_error(errors::kMissingField,
                              "otio: Clip source_range missing start_time/duration at " +
                                  item_loc));
          }
          const auto in_ticks =
              parse_otio_rational_time_ticks(*st_v, item_loc + ".start_time");
          if (!in_ticks.has_value()) {
            return qcore::result<timeline_project>::err(in_ticks.error());
          }
          const auto dur_ticks =
              parse_otio_rational_time_ticks(*dur_v, item_loc + ".duration");
          if (!dur_ticks.has_value()) {
            return qcore::result<timeline_project>::err(dur_ticks.error());
          }

          clip_item clip;
          clip.id = "otio-clip-" + std::to_string(++clip_counter);
          clip.name = string_field(item, "name", clip.id);
          clip.start_ticks = cursor_ticks;
          clip.end_ticks = cursor_ticks + dur_ticks.value();
          clip.in_ticks = in_ticks.value();
          clip.out_ticks = in_ticks.value() + dur_ticks.value();
          cursor_ticks = clip.end_ticks;
          seq.duration_ticks = std::max(seq.duration_ticks, clip.end_ticks);

          if (const qcore::json::value* mr = find_field(item, "media_reference");
              mr != nullptr && mr->is_object()) {
            const std::string mr_schema = string_field(*mr, "OTIO_SCHEMA");
            if (mr_schema.rfind("ExternalReference.", 0) == 0) {
              media_ref mref;
              mref.id = "otio-media-" + std::to_string(++media_counter);
              mref.name = string_field(*mr, "name", clip.name);
              mref.path = string_field(*mr, "target_url");
              clip.media_id = mref.id;
              project.media.push_back(std::move(mref));
              project.report.record_understood();
            } else if (!mr_schema.empty() &&
                       mr_schema.rfind("MissingReference.", 0) != 0) {
              project.report.record_dropped(import_finding{
                  .kind = "otio_unsupported_media_reference",
                  .location = item_loc + ".media_reference",
                  .detail = "unsupported OTIO media reference schema '" +
                            mr_schema + "'",
              });
            }
          }

          if (const qcore::json::value* effs = find_field(item, "effects");
              effs != nullptr && effs->is_array()) {
            for (const qcore::json::value& eff : effs->as_array()) {
              if (!eff.is_object()) {
                continue;
              }
              const std::string eff_schema = string_field(eff, "OTIO_SCHEMA");
              project.report.record_dropped(import_finding{
                  .kind = "otio_effect",
                  .location = item_loc + ".effects",
                  .detail = "unmapped OTIO effect schema '" + eff_schema +
                            "' (" + string_field(eff, "effect_name") + ")",
              });
            }
          }

          trk.clips.push_back(std::move(clip));
          project.report.record_understood();
          continue;
        }

        // Unknown / unsupported OTIO schema (e.g. Stack nested composition)
        project.report.record_dropped(import_finding{
            .kind = "otio_unsupported_schema",
            .location = item_loc,
            .detail = "unsupported OTIO item schema '" + item_schema + "'",
        });
      }
    }

    seq.tracks.push_back(std::move(trk));
  }

  project.sequences.push_back(std::move(seq));
  return qcore::result<timeline_project>::ok(std::move(project));
}

qcore::result<std::string> write_otio(const timeline_project& project) {
  if (project.sequences.empty()) {
    return qcore::result<std::string>::err(make_error(errors::kMissingField,
                      "otio: cannot write project with zero sequences"));
  }
  const sequence& seq = project.sequences.front();

  auto find_media = [&](std::string_view media_id) -> const media_ref* {
    for (const media_ref& m : project.media) {
      if (m.id == media_id) {
        return &m;
      }
    }
    return nullptr;
  };

  qcore::json::value::array_type track_arr;
  for (std::size_t ti = 0; ti < seq.tracks.size(); ++ti) {
    const track& trk = seq.tracks[ti];
    qcore::json::value::array_type children;
    std::int64_t cursor_ticks = 0;
    for (const clip_item& clip : trk.clips) {
      if (clip.start_ticks > cursor_ticks) {
        qcore::json::value::object_type gap;
        gap.emplace_back("OTIO_SCHEMA", qcore::json::value::string("Gap.1"));
        gap.emplace_back("name", qcore::json::value::string(""));
        gap.emplace_back(
            "source_range",
            make_otio_time_range(0, clip.start_ticks - cursor_ticks, seq.fps));
        children.push_back(qcore::json::value::object(std::move(gap)));
      }

      qcore::json::value::object_type clip_obj;
      clip_obj.emplace_back("OTIO_SCHEMA", qcore::json::value::string("Clip.2"));
      clip_obj.emplace_back("name", qcore::json::value::string(clip.name));
      clip_obj.emplace_back(
          "source_range",
          make_otio_time_range(clip.in_ticks,
                               std::max<std::int64_t>(0, clip.end_ticks - clip.start_ticks),
                               seq.fps));
      if (const media_ref* mref = find_media(clip.media_id); mref != nullptr) {
        qcore::json::value::object_type mr;
        mr.emplace_back("OTIO_SCHEMA",
                        qcore::json::value::string("ExternalReference.1"));
        mr.emplace_back("name", qcore::json::value::string(mref->name));
        mr.emplace_back("target_url", qcore::json::value::string(mref->path));
        clip_obj.emplace_back("media_reference",
                              qcore::json::value::object(std::move(mr)));
      }
      children.push_back(qcore::json::value::object(std::move(clip_obj)));
      cursor_ticks = clip.end_ticks;
    }

    qcore::json::value::object_type trk_obj;
    trk_obj.emplace_back("OTIO_SCHEMA", qcore::json::value::string("Track.1"));
    trk_obj.emplace_back("name", qcore::json::value::string(trk.name));
    trk_obj.emplace_back(
        "kind",
        qcore::json::value::string(trk.kind == track_kind::audio ? "Audio" : "Video"));
    trk_obj.emplace_back("children", qcore::json::value::array(std::move(children)));

    // Attach sequence markers to the first track so they round-trip.
    if (ti == 0 && !seq.markers.empty()) {
      qcore::json::value::array_type mk_arr;
      for (const marker& mk : seq.markers) {
        qcore::json::value::object_type mk_obj;
        mk_obj.emplace_back("OTIO_SCHEMA", qcore::json::value::string("Marker.2"));
        mk_obj.emplace_back("name", qcore::json::value::string(mk.name));
        mk_obj.emplace_back("comment", qcore::json::value::string(mk.comment));
        mk_obj.emplace_back(
            "marked_range",
            make_otio_time_range(mk.position_ticks, mk.duration_ticks, seq.fps));
        mk_arr.push_back(qcore::json::value::object(std::move(mk_obj)));
      }
      trk_obj.emplace_back("markers", qcore::json::value::array(std::move(mk_arr)));
    }

    track_arr.push_back(qcore::json::value::object(std::move(trk_obj)));
  }

  qcore::json::value::object_type stack_obj;
  stack_obj.emplace_back("OTIO_SCHEMA", qcore::json::value::string("Stack.1"));
  stack_obj.emplace_back("name", qcore::json::value::string("tracks"));
  stack_obj.emplace_back("children", qcore::json::value::array(std::move(track_arr)));

  qcore::json::value::object_type root;
  root.emplace_back("OTIO_SCHEMA", qcore::json::value::string("Timeline.1"));
  root.emplace_back("name", qcore::json::value::string(seq.name));
  root.emplace_back("global_start_time", make_otio_rational_time(0, seq.fps));
  root.emplace_back("tracks", qcore::json::value::object(std::move(stack_obj)));
  return qcore::result<std::string>::ok(
      qcore::json::value::object(std::move(root)).to_string());
}

// ===========================================================================
// EDL CMX 3600 (Stage 10)
// ===========================================================================

qcore::result<timeline_project> read_edl(std::string_view text,
                                         rational_rate fps) {
  timeline_project project;
  project.source_format = "edl-cmx3600";
  project.source_version = "3600";

  sequence seq;
  seq.id = "edl-seq-1";
  seq.name = "Untitled EDL";
  seq.fps = fps;

  track video_track;
  video_track.kind = track_kind::video;
  video_track.index = 0;
  video_track.name = "V1";

  track audio_track;
  audio_track.kind = track_kind::audio;
  audio_track.index = 0;
  audio_track.name = "A1";

  clip_item* last_clip = nullptr;
  std::size_t line_no = 0;
  std::size_t pos = 0;

  while (pos <= text.size()) {
    const std::size_t nl = text.find('\n', pos);
    const std::string_view raw_line =
        (nl == std::string_view::npos) ? text.substr(pos)
                                       : text.substr(pos, nl - pos);
    pos = (nl == std::string_view::npos) ? text.size() + 1 : nl + 1;
    ++line_no;

    const std::string_view line = trim_sv(raw_line);
    if (line.empty()) {
      continue;
    }

    if (line.rfind("TITLE:", 0) == 0) {
      seq.name = std::string(trim_sv(line.substr(6)));
      project.name = seq.name;
      project.report.record_understood();
      continue;
    }
    if (line.rfind("FCM:", 0) == 0) {
      project.report.record_understood();
      continue;
    }
    if (line.rfind("* FROM CLIP NAME:", 0) == 0) {
      if (last_clip != nullptr) {
        last_clip->name = std::string(trim_sv(line.substr(17)));
      }
      project.report.record_understood();
      continue;
    }
    if (line.rfind("M2", 0) == 0) {
      project.report.record_dropped(import_finding{
          .kind = "edl_speed_change",
          .location = "line " + std::to_string(line_no),
          .detail = "CMX 3600 M2 motion-memory speed line is not applied",
      });
      continue;
    }
    if (line.front() == '*') {
      continue;
    }

    const auto tokens = split_ws(line);
    if (tokens.size() < 8 || !is_three_digits(tokens[0])) {
      project.report.record_dropped(import_finding{
          .kind = "edl_unrecognized_line",
          .location = "line " + std::to_string(line_no),
          .detail = "unrecognized EDL line: " + std::string(line),
      });
      continue;
    }

    // Event format:
    // 001 REEL V C src_in src_out rec_in rec_out
    // 002 REEL V D 024 src_in src_out rec_in rec_out
    const std::string_view event_id = tokens[0];
    const std::string_view reel = tokens[1];
    const std::string_view channel = tokens[2];
    const std::string_view edit_type = tokens[3];

    std::size_t tc_start = 4;
    std::int64_t transition_frames = 0;
    if (edit_type == "D" || edit_type.rfind('W', 0) == 0) {
      if (tokens.size() < 9) {
        return qcore::result<timeline_project>::err(make_error(errors::kMalformedContainer,
                          "edl: dissolve/wipe event missing duration at line " +
                              std::to_string(line_no)));
      }
      std::int64_t dur_f = 0;
      const auto [ptr, ec] = std::from_chars(
          tokens[4].data(), tokens[4].data() + tokens[4].size(), dur_f);
      if (ec != std::errc{} || ptr != tokens[4].data() + tokens[4].size()) {
        return qcore::result<timeline_project>::err(make_error(errors::kInvalidTime,
                          "edl: invalid transition duration '" +
                              std::string(tokens[4]) + "' at line " +
                              std::to_string(line_no)));
      }
      transition_frames = dur_f;
      tc_start = 5;
    }

    if (tokens.size() < tc_start + 4) {
      return qcore::result<timeline_project>::err(make_error(errors::kMalformedContainer,
                        "edl: event " + std::string(event_id) +
                            " missing 4 SMPTE timecodes at line " +
                            std::to_string(line_no)));
    }

    const std::string loc = "line " + std::to_string(line_no);
    const auto src_in = parse_smpte_timecode_ticks(tokens[tc_start], fps, loc);
    const auto src_out = parse_smpte_timecode_ticks(tokens[tc_start + 1], fps, loc);
    const auto rec_in = parse_smpte_timecode_ticks(tokens[tc_start + 2], fps, loc);
    const auto rec_out = parse_smpte_timecode_ticks(tokens[tc_start + 3], fps, loc);
    if (!src_in.has_value()) {
      return qcore::result<timeline_project>::err(src_in.error());
    }
    if (!src_out.has_value()) {
      return qcore::result<timeline_project>::err(src_out.error());
    }
    if (!rec_in.has_value()) {
      return qcore::result<timeline_project>::err(rec_in.error());
    }
    if (!rec_out.has_value()) {
      return qcore::result<timeline_project>::err(rec_out.error());
    }

    clip_item clip;
    clip.id = "edl-" + std::string(event_id);
    clip.name = std::string(reel);
    clip.media_id = std::string(reel);
    clip.in_ticks = src_in.value();
    clip.out_ticks = src_out.value();
    clip.start_ticks = rec_in.value();
    clip.end_ticks = rec_out.value();
    seq.duration_ticks = std::max(seq.duration_ticks, clip.end_ticks);

    track& target = (channel == "A" || channel == "AA") ? audio_track : video_track;
    if (transition_frames > 0) {
      const auto transition_ticks = frames_to_ticks(transition_frames, fps);
      if (!transition_ticks.has_value()) {
        return qcore::result<timeline_project>::err(transition_ticks.error());
      }
      transition_ref tr;
      tr.name = (edit_type == "D") ? "Dissolve" : std::string(edit_type);
      tr.start_ticks = clip.start_ticks;
      tr.duration_ticks = transition_ticks.value();
      target.transitions.push_back(std::move(tr));
    }
    target.clips.push_back(std::move(clip));
    last_clip = &target.clips.back();
    project.report.record_understood();
  }

  if (!video_track.clips.empty()) {
    seq.tracks.push_back(std::move(video_track));
  }
  if (!audio_track.clips.empty()) {
    seq.tracks.push_back(std::move(audio_track));
  }
  if (project.name.empty()) {
    project.name = seq.name;
  }
  project.sequences.push_back(std::move(seq));
  return qcore::result<timeline_project>::ok(std::move(project));
}

qcore::result<std::string> write_edl(const timeline_project& project) {
  if (project.sequences.empty()) {
    return qcore::result<std::string>::err(make_error(errors::kMissingField,
                      "edl: cannot write project with zero sequences"));
  }
  const sequence& seq = project.sequences.front();
  std::ostringstream out;
  out << "TITLE: " << seq.name << "\n";
  out << "FCM: NON-DROP FRAME\n\n";

  std::size_t event_num = 1;
  for (const track& trk : seq.tracks) {
    const char* ch = (trk.kind == track_kind::audio) ? "A" : "V";
    for (const clip_item& clip : trk.clips) {
      char num_buf[16];
      std::snprintf(num_buf, sizeof(num_buf), "%03zu", event_num++);
      const std::string reel = clip.media_id.empty() ? "AX" : clip.media_id;
      out << num_buf << "  " << reel << "  " << ch << "  C        "
          << format_smpte_timecode(clip.in_ticks, seq.fps) << " "
          << format_smpte_timecode(clip.out_ticks, seq.fps) << " "
          << format_smpte_timecode(clip.start_ticks, seq.fps) << " "
          << format_smpte_timecode(clip.end_ticks, seq.fps) << "\n";
      if (!clip.name.empty() && clip.name != reel) {
        out << "* FROM CLIP NAME: " << clip.name << "\n";
      }
    }
  }
  return qcore::result<std::string>::ok(out.str());
}

// ===========================================================================
// .fcproj reader (Stage 11 — read-only foreign format "filmcraft.project")
// ===========================================================================

qcore::result<timeline_project> read_fcproj(std::string_view json) {
  const auto parsed =
      qcore::json::parse(std::string(json), qcore::json::parse_options{.allow_arrays = true});
  if (!parsed.has_value()) {
    return qcore::result<timeline_project>::err(make_error(errors::kMalformedJson,
                      "fcproj: " + parsed.error().message));
  }
  const qcore::json::value& root = parsed.value();
  if (!root.is_object()) {
    return qcore::result<timeline_project>::err(make_error(errors::kMalformedJson,
                      "fcproj: root document must be a JSON object"));
  }

  const std::string format = string_field(root, "format");
  if (format != "filmcraft.project") {
    return qcore::result<timeline_project>::err(make_error(errors::kMissingField,
                      "fcproj: expected format 'filmcraft.project', got '" +
                          format + "'"));
  }

  const qcore::json::value* ver_v = find_field(root, "schema_version");
  if (ver_v == nullptr || !ver_v->is_number()) {
    return qcore::result<timeline_project>::err(make_error(errors::kMissingField,
                      "fcproj: missing numeric 'schema_version'"));
  }
  const double ver_d = ver_v->as_number();
  if (!std::isfinite(ver_d) || ver_d < 1.0 ||
      ver_d != std::floor(ver_d)) {
    return qcore::result<timeline_project>::err(make_error(errors::kUnsupportedVersion,
                      "fcproj: invalid schema_version"));
  }
  const auto schema_version = static_cast<std::uint32_t>(ver_d);
  if (schema_version > kMaxSupportedFcprojVersion) {
    return qcore::result<timeline_project>::err(make_error(errors::kUnsupportedVersion,
                      "fcproj: schema_version " +
                          std::to_string(schema_version) +
                          " is newer than supported version " +
                          std::to_string(kMaxSupportedFcprojVersion)));
  }

  timeline_project project;
  project.source_format = "fcproj";
  project.source_version = std::to_string(schema_version);
  project.name = string_field(root, "name", "Untitled Project");
  project.report.record_understood();

  // Bins
  if (const qcore::json::value* bins_v = find_field(root, "bins");
      bins_v != nullptr && bins_v->is_array()) {
    for (const qcore::json::value& b_obj : bins_v->as_array()) {
      if (!b_obj.is_object()) {
        continue;
      }
      bin b;
      b.id = string_field(b_obj, "id");
      b.name = string_field(b_obj, "name");
      if (const qcore::json::value* ids_v = find_field(b_obj, "item_ids");
          ids_v != nullptr && ids_v->is_array()) {
        for (const qcore::json::value& id_v : ids_v->as_array()) {
          if (id_v.is_string()) {
            b.item_ids.push_back(id_v.as_string());
          }
        }
      }
      project.bins.push_back(std::move(b));
      project.report.record_understood();
    }
  }

  // Media
  if (const qcore::json::value* media_v = find_field(root, "media");
      media_v != nullptr && media_v->is_array()) {
    for (const qcore::json::value& m_obj : media_v->as_array()) {
      if (!m_obj.is_object()) {
        continue;
      }
      media_ref m;
      m.id = string_field(m_obj, "id");
      m.name = string_field(m_obj, "name");
      m.path = string_field(m_obj, "path");
      if (const qcore::json::value* dur_v = find_field(m_obj, "duration_ticks");
          dur_v != nullptr && dur_v->is_number()) {
        m.duration_ticks = static_cast<std::int64_t>(std::llround(dur_v->as_number()));
      }
      project.media.push_back(std::move(m));
      project.report.record_understood();
    }
  }

  // LUTs
  if (const qcore::json::value* luts_v = find_field(root, "luts");
      luts_v != nullptr && luts_v->is_array()) {
    for (const qcore::json::value& lut_v : luts_v->as_array()) {
      if (lut_v.is_string()) {
        project.lut_paths.push_back(lut_v.as_string());
        project.report.record_understood();
      }
    }
  }

  // Sequences
  if (const qcore::json::value* seqs_v = find_field(root, "sequences");
      seqs_v != nullptr && seqs_v->is_array()) {
    for (std::size_t si = 0; si < seqs_v->as_array().size(); ++si) {
      const qcore::json::value& s_obj = seqs_v->as_array()[si];
      if (!s_obj.is_object()) {
        continue;
      }
      sequence seq;
      seq.id = string_field(s_obj, "id", "seq-" + std::to_string(si + 1));
      seq.name = string_field(s_obj, "name", seq.id);
      if (const qcore::json::value* fps_v = find_field(s_obj, "fps");
          fps_v != nullptr && fps_v->is_object()) {
        const qcore::json::value* num_v = find_field(*fps_v, "num");
        const qcore::json::value* den_v = find_field(*fps_v, "den");
        if (num_v != nullptr && num_v->is_number() && den_v != nullptr &&
            den_v->is_number()) {
          seq.fps = rational_rate{
              static_cast<std::int64_t>(std::llround(num_v->as_number())),
              static_cast<std::int64_t>(std::llround(den_v->as_number())),
          };
        }
      }
      if (const qcore::json::value* tracks_v = find_field(s_obj, "tracks");
          tracks_v != nullptr && tracks_v->is_array()) {
        for (std::size_t ti = 0; ti < tracks_v->as_array().size(); ++ti) {
          const qcore::json::value& t_obj = tracks_v->as_array()[ti];
          if (!t_obj.is_object()) {
            continue;
          }
          track trk;
          const std::string kind = string_field(t_obj, "kind", "video");
          trk.kind = (kind == "audio") ? track_kind::audio : track_kind::video;
          trk.index = static_cast<std::uint32_t>(ti);
          trk.name = string_field(t_obj, "name", "T" + std::to_string(ti + 1));

          if (const qcore::json::value* items_v = find_field(t_obj, "items");
              items_v != nullptr && items_v->is_array()) {
            for (std::size_t ii = 0; ii < items_v->as_array().size(); ++ii) {
              const qcore::json::value& i_obj = items_v->as_array()[ii];
              if (!i_obj.is_object()) {
                continue;
              }
              clip_item clip;
              clip.id = string_field(i_obj, "id", "item-" + std::to_string(ii + 1));
              clip.name = string_field(i_obj, "name", clip.id);
              clip.media_id = string_field(i_obj, "media_id");
              auto read_i64 = [&](std::string_view k) -> std::int64_t {
                const qcore::json::value* f = find_field(i_obj, k);
                if (f != nullptr && f->is_number()) {
                  return static_cast<std::int64_t>(std::llround(f->as_number()));
                }
                return 0;
              };
              clip.start_ticks = read_i64("start_ticks");
              clip.end_ticks = read_i64("end_ticks");
              clip.in_ticks = read_i64("in_ticks");
              clip.out_ticks = read_i64("out_ticks");
              seq.duration_ticks = std::max(seq.duration_ticks, clip.end_ticks);

              if (const qcore::json::value* effs_v = find_field(i_obj, "effects");
                  effs_v != nullptr && effs_v->is_array()) {
                for (const qcore::json::value& e_obj : effs_v->as_array()) {
                  if (!e_obj.is_object()) {
                    continue;
                  }
                  const std::string eff_id = string_field(e_obj, "id");
                  if (!is_known_fcproj_effect(eff_id)) {
                    project.report.record_dropped(import_finding{
                        .kind = "fcproj_unmapped_effect",
                        .location = "sequences[" + std::to_string(si) + "].tracks[" +
                                    std::to_string(ti) + "].items[" +
                                    std::to_string(ii) + "]",
                        .detail = "unmapped effect id '" + eff_id + "'",
                    });
                    continue;
                  }
                  effect_ref eff;
                  eff.id = eff_id;
                  eff.name = string_field(e_obj, "name", eff_id);
                  if (const qcore::json::value* en_v = find_field(e_obj, "enabled");
                      en_v != nullptr && en_v->is_boolean()) {
                    eff.enabled = en_v->as_boolean();
                  }
                  if (const qcore::json::value* p_obj = find_field(e_obj, "params");
                      p_obj != nullptr && p_obj->is_object()) {
                    for (const auto& [pname, pval] : p_obj->as_object()) {
                      if (pval.is_number()) {
                        eff.numeric_params.push_back(effect_param_ref{
                            .name = pname,
                            .value = pval.as_number(),
                            .parameter_id = std::string{},
                        });
                      }
                    }
                  }
                  clip.effects.push_back(std::move(eff));
                  project.report.record_understood();
                }
              }

              trk.clips.push_back(std::move(clip));
              project.report.record_understood();
            }
          }
          seq.tracks.push_back(std::move(trk));
          project.report.record_understood();
        }
      }

      if (const qcore::json::value* mks_v = find_field(s_obj, "markers");
          mks_v != nullptr && mks_v->is_array()) {
        for (const qcore::json::value& mk_obj : mks_v->as_array()) {
          if (!mk_obj.is_object()) {
            continue;
          }
          marker mk;
          mk.name = string_field(mk_obj, "name");
          mk.comment = string_field(mk_obj, "comment");
          if (const qcore::json::value* pos_v = find_field(mk_obj, "position_ticks");
              pos_v != nullptr && pos_v->is_number()) {
            mk.position_ticks =
                static_cast<std::int64_t>(std::llround(pos_v->as_number()));
          }
          if (const qcore::json::value* dur_v = find_field(mk_obj, "duration_ticks");
              dur_v != nullptr && dur_v->is_number()) {
            mk.duration_ticks =
                static_cast<std::int64_t>(std::llround(dur_v->as_number()));
          }
          seq.markers.push_back(std::move(mk));
          project.report.record_understood();
        }
      }

      project.sequences.push_back(std::move(seq));
      project.report.record_understood();
    }
  }

  return qcore::result<timeline_project>::ok(std::move(project));
}

}  // namespace qcore::interchange
