// qcore::interchange::qdproj — native Qassimz project format (.qdproj)
// reader and writer (pretty-printed UTF-8 JSON, exact integer ticks, embedded
// qcore-color presets and effects).
#include "qcore/interchange/formats.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qcore/interchange/errors.hpp"
#include "qcore/json/json.hpp"

namespace qcore::interchange {
namespace {

using qcore::interchange::errors::make_error;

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
  const qcore::json::value* f = find_field(obj, key);
  if (f != nullptr && f->is_string()) {
    return f->as_string();
  }
  return fallback;
}

[[nodiscard]] std::int64_t i64_field(const qcore::json::value& obj,
                                     std::string_view key,
                                     std::int64_t fallback = 0) {
  const qcore::json::value* f = find_field(obj, key);
  if (f != nullptr && f->is_number() && std::isfinite(f->as_number())) {
    return static_cast<std::int64_t>(std::llround(f->as_number()));
  }
  return fallback;
}

// Deterministic 2-space pretty-printer for qcore::json::value so .qdproj files
// are human-readable and cleanly diffable.
void pretty_print_json(const qcore::json::value& val,
                       std::size_t indent,
                       std::string& out) {
  auto emit_indent = [&](std::size_t spaces) { out.append(spaces, ' '); };

  switch (val.kind_of()) {
    case qcore::json::value::kind::null:
    case qcore::json::value::kind::boolean:
    case qcore::json::value::kind::number:
    case qcore::json::value::kind::string:
      out.append(val.to_string());
      return;
    case qcore::json::value::kind::array: {
      const auto& arr = val.as_array();
      if (arr.empty()) {
        out.append("[]");
        return;
      }
      out.append("[\n");
      for (std::size_t i = 0; i < arr.size(); ++i) {
        emit_indent(indent + 2);
        pretty_print_json(arr[i], indent + 2, out);
        if (i + 1 < arr.size()) {
          out.push_back(',');
        }
        out.push_back('\n');
      }
      emit_indent(indent);
      out.push_back(']');
      return;
    }
    case qcore::json::value::kind::object: {
      const auto& obj = val.as_object();
      if (obj.empty()) {
        out.append("{}");
        return;
      }
      out.append("{\n");
      for (std::size_t i = 0; i < obj.size(); ++i) {
        emit_indent(indent + 2);
        out.append(qcore::json::value::string(obj[i].first).to_string());
        out.append(": ");
        pretty_print_json(obj[i].second, indent + 2, out);
        if (i + 1 < obj.size()) {
          out.push_back(',');
        }
        out.push_back('\n');
      }
      emit_indent(indent);
      out.push_back('}');
      return;
    }
  }
}

[[nodiscard]] bool is_known_qdproj_root_key(std::string_view key) noexcept {
  return key == "format" || key == "schema_version" ||
         key == "timebase_ticks_per_second" || key == "name" ||
         key == "source_format" || key == "source_version" || key == "bins" ||
         key == "media" || key == "luts" || key == "color_presets" ||
         key == "sequences";
}

}  // namespace

qcore::result<timeline_project> read_qdproj(std::string_view json) {
  const auto parsed = qcore::json::parse(
      std::string(json), qcore::json::parse_options{.allow_arrays = true});
  if (!parsed.has_value()) {
    return qcore::result<timeline_project>::err(
        make_error(errors::kMalformedJson,
                   "qdproj: " + parsed.error().message));
  }
  const qcore::json::value& root = parsed.value();
  if (!root.is_object()) {
    return qcore::result<timeline_project>::err(
        make_error(errors::kMalformedJson,
                   "qdproj: root document must be a JSON object"));
  }

  const std::string format = string_field(root, "format");
  if (format != kQdprojFormatId) {
    return qcore::result<timeline_project>::err(make_error(
        errors::kMissingField,
        "qdproj: expected format '" + std::string(kQdprojFormatId) +
            "', got '" + format + "'"));
  }

  const qcore::json::value* ver_v = find_field(root, "schema_version");
  if (ver_v == nullptr || !ver_v->is_number()) {
    return qcore::result<timeline_project>::err(
        make_error(errors::kMissingField,
                   "qdproj: missing numeric 'schema_version'"));
  }
  const double ver_d = ver_v->as_number();
  if (!std::isfinite(ver_d) || ver_d < 1.0 || ver_d != std::floor(ver_d)) {
    return qcore::result<timeline_project>::err(
        make_error(errors::kUnsupportedVersion,
                   "qdproj: invalid schema_version"));
  }
  const auto schema_version = static_cast<std::uint32_t>(ver_d);
  if (schema_version > kMaxSupportedQdprojVersion) {
    return qcore::result<timeline_project>::err(make_error(
        errors::kUnsupportedVersion,
        "qdproj: schema_version " + std::to_string(schema_version) +
            " is newer than supported version " +
            std::to_string(kMaxSupportedQdprojVersion)));
  }

  timeline_project project;
  project.source_format = "qdproj";
  project.source_version = std::to_string(schema_version);
  project.name = string_field(root, "name", "Untitled Qassimz Project");
  project.report.record_understood();

  // Report any unrecognized top-level extension fields explicitly.
  for (const auto& [k, _] : root.as_object()) {
    if (!is_known_qdproj_root_key(k)) {
      project.report.record_dropped(import_finding{
          .kind = "qdproj_unknown_field",
          .location = "root." + k,
          .detail = "unrecognized .qdproj top-level field '" + k + "'",
      });
    }
  }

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
      m.duration_ticks = i64_field(m_obj, "duration_ticks", 0);
      project.media.push_back(std::move(m));
      project.report.record_understood();
    }
  }

  // LUTs
  if (const qcore::json::value* luts_v = find_field(root, "luts");
      luts_v != nullptr && luts_v->is_array()) {
    for (const qcore::json::value& lv : luts_v->as_array()) {
      if (lv.is_string()) {
        project.lut_paths.push_back(lv.as_string());
        project.report.record_understood();
      }
    }
  }

  // Project-level color presets (stored as nested JSON objects or raw strings)
  if (const qcore::json::value* cp_v = find_field(root, "color_presets");
      cp_v != nullptr && cp_v->is_array()) {
    for (const qcore::json::value& p_val : cp_v->as_array()) {
      if (p_val.is_object()) {
        project.color_presets_json.push_back(p_val.to_string());
        project.report.record_understood();
      } else if (p_val.is_string()) {
        project.color_presets_json.push_back(p_val.as_string());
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
      seq.duration_ticks = i64_field(s_obj, "duration_ticks", 0);
      if (const qcore::json::value* fps_v = find_field(s_obj, "fps");
          fps_v != nullptr && fps_v->is_object()) {
        const std::int64_t num = i64_field(*fps_v, "num", 24);
        const std::int64_t den = i64_field(*fps_v, "den", 1);
        if (num > 0 && den > 0) {
          seq.fps = rational_rate{num, den};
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
          trk.index = static_cast<std::uint32_t>(
              std::max<std::int64_t>(0, i64_field(t_obj, "index", static_cast<std::int64_t>(ti))));
          trk.name = string_field(t_obj, "name",
                                  (trk.kind == track_kind::audio ? "A" : "V") +
                                      std::to_string(trk.index + 1));

          if (const qcore::json::value* clips_v = find_field(t_obj, "clips");
              clips_v != nullptr && clips_v->is_array()) {
            for (std::size_t ci = 0; ci < clips_v->as_array().size(); ++ci) {
              const qcore::json::value& c_obj = clips_v->as_array()[ci];
              if (!c_obj.is_object()) {
                continue;
              }
              clip_item clip;
              clip.id = string_field(c_obj, "id", "clip-" + std::to_string(ci + 1));
              clip.name = string_field(c_obj, "name", clip.id);
              clip.media_id = string_field(c_obj, "media_id");
              clip.start_ticks = i64_field(c_obj, "start_ticks", 0);
              clip.end_ticks = i64_field(c_obj, "end_ticks", 0);
              clip.in_ticks = i64_field(c_obj, "in_ticks", 0);
              clip.out_ticks = i64_field(c_obj, "out_ticks", 0);
              seq.duration_ticks = std::max(seq.duration_ticks, clip.end_ticks);

              if (const qcore::json::value* cp = find_field(c_obj, "color_preset");
                  cp != nullptr) {
                if (cp->is_object()) {
                  clip.color_preset_json = cp->to_string();
                } else if (cp->is_string()) {
                  clip.color_preset_json = cp->as_string();
                }
              }

              if (const qcore::json::value* effs_v = find_field(c_obj, "effects");
                  effs_v != nullptr && effs_v->is_array()) {
                for (const qcore::json::value& e_obj : effs_v->as_array()) {
                  if (!e_obj.is_object()) {
                    continue;
                  }
                  effect_ref eff;
                  eff.id = string_field(e_obj, "id");
                  eff.name = string_field(e_obj, "name", eff.id);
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

          if (const qcore::json::value* trs_v = find_field(t_obj, "transitions");
              trs_v != nullptr && trs_v->is_array()) {
            for (const qcore::json::value& tr_obj : trs_v->as_array()) {
              if (!tr_obj.is_object()) {
                continue;
              }
              transition_ref tr;
              tr.name = string_field(tr_obj, "name", "Transition");
              tr.start_ticks = i64_field(tr_obj, "start_ticks", 0);
              tr.duration_ticks = i64_field(tr_obj, "duration_ticks", 0);
              trk.transitions.push_back(std::move(tr));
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
          mk.position_ticks = i64_field(mk_obj, "position_ticks", 0);
          mk.duration_ticks = i64_field(mk_obj, "duration_ticks", 0);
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

qcore::result<std::string> write_qdproj(const timeline_project& project) {
  using qcore::json::value;

  auto parse_embedded_json_or_string = [](const std::string& raw) -> value {
    const auto parsed = qcore::json::parse(
        raw, qcore::json::parse_options{.allow_arrays = true});
    if (parsed.has_value()) {
      return parsed.value();
    }
    return value::string(raw);
  };

  value::object_type root;
  root.emplace_back("format", value::string(kQdprojFormatId));
  root.emplace_back("schema_version",
                    value::unsigned_integer(kMaxSupportedQdprojVersion));
  root.emplace_back("timebase_ticks_per_second",
                    value::integer(kTicksPerSecond));
  root.emplace_back("name", value::string(project.name));

  value::array_type bins_arr;
  for (const bin& b : project.bins) {
    value::object_type b_obj;
    b_obj.emplace_back("id", value::string(b.id));
    b_obj.emplace_back("name", value::string(b.name));
    value::array_type ids_arr;
    for (const std::string& id : b.item_ids) {
      ids_arr.push_back(value::string(id));
    }
    b_obj.emplace_back("item_ids", value::array(std::move(ids_arr)));
    bins_arr.push_back(value::object(std::move(b_obj)));
  }
  root.emplace_back("bins", value::array(std::move(bins_arr)));

  value::array_type media_arr;
  for (const media_ref& m : project.media) {
    value::object_type m_obj;
    m_obj.emplace_back("id", value::string(m.id));
    m_obj.emplace_back("name", value::string(m.name));
    m_obj.emplace_back("path", value::string(m.path));
    m_obj.emplace_back("duration_ticks", value::integer(m.duration_ticks));
    media_arr.push_back(value::object(std::move(m_obj)));
  }
  root.emplace_back("media", value::array(std::move(media_arr)));

  value::array_type luts_arr;
  for (const std::string& lut : project.lut_paths) {
    luts_arr.push_back(value::string(lut));
  }
  root.emplace_back("luts", value::array(std::move(luts_arr)));

  value::array_type presets_arr;
  for (const std::string& preset_json : project.color_presets_json) {
    presets_arr.push_back(parse_embedded_json_or_string(preset_json));
  }
  root.emplace_back("color_presets", value::array(std::move(presets_arr)));

  value::array_type seqs_arr;
  for (const sequence& seq : project.sequences) {
    value::object_type s_obj;
    s_obj.emplace_back("id", value::string(seq.id));
    s_obj.emplace_back("name", value::string(seq.name));
    value::object_type fps_obj;
    fps_obj.emplace_back("num", value::integer(seq.fps.num));
    fps_obj.emplace_back("den", value::integer(seq.fps.den));
    s_obj.emplace_back("fps", value::object(std::move(fps_obj)));
    s_obj.emplace_back("duration_ticks", value::integer(seq.duration_ticks));

    value::array_type tracks_arr;
    for (const track& trk : seq.tracks) {
      value::object_type t_obj;
      t_obj.emplace_back(
          "kind",
          value::string(trk.kind == track_kind::audio ? "audio" : "video"));
      t_obj.emplace_back("index", value::unsigned_integer(trk.index));
      t_obj.emplace_back("name", value::string(trk.name));

      value::array_type clips_arr;
      for (const clip_item& clip : trk.clips) {
        value::object_type c_obj;
        c_obj.emplace_back("id", value::string(clip.id));
        c_obj.emplace_back("name", value::string(clip.name));
        c_obj.emplace_back("media_id", value::string(clip.media_id));
        c_obj.emplace_back("start_ticks", value::integer(clip.start_ticks));
        c_obj.emplace_back("end_ticks", value::integer(clip.end_ticks));
        c_obj.emplace_back("in_ticks", value::integer(clip.in_ticks));
        c_obj.emplace_back("out_ticks", value::integer(clip.out_ticks));

        if (!clip.color_preset_json.empty()) {
          c_obj.emplace_back("color_preset",
                             parse_embedded_json_or_string(clip.color_preset_json));
        }

        if (!clip.effects.empty()) {
          value::array_type effs_arr;
          for (const effect_ref& eff : clip.effects) {
            value::object_type e_obj;
            e_obj.emplace_back("id", value::string(eff.id));
            e_obj.emplace_back("name", value::string(eff.name));
            e_obj.emplace_back("enabled", value::boolean(eff.enabled));
            value::object_type params_obj;
            for (const effect_param_ref& ep : eff.numeric_params) {
              params_obj.emplace_back(ep.name, value::number(ep.value));
            }
            e_obj.emplace_back("params", value::object(std::move(params_obj)));
            effs_arr.push_back(value::object(std::move(e_obj)));
          }
          c_obj.emplace_back("effects", value::array(std::move(effs_arr)));
        }

        clips_arr.push_back(value::object(std::move(c_obj)));
      }
      t_obj.emplace_back("clips", value::array(std::move(clips_arr)));

      if (!trk.transitions.empty()) {
        value::array_type trs_arr;
        for (const transition_ref& tr : trk.transitions) {
          value::object_type tr_obj;
          tr_obj.emplace_back("name", value::string(tr.name));
          tr_obj.emplace_back("start_ticks", value::integer(tr.start_ticks));
          tr_obj.emplace_back("duration_ticks",
                              value::integer(tr.duration_ticks));
          trs_arr.push_back(value::object(std::move(tr_obj)));
        }
        t_obj.emplace_back("transitions", value::array(std::move(trs_arr)));
      }

      tracks_arr.push_back(value::object(std::move(t_obj)));
    }
    s_obj.emplace_back("tracks", value::array(std::move(tracks_arr)));

    if (!seq.markers.empty()) {
      value::array_type mks_arr;
      for (const marker& mk : seq.markers) {
        value::object_type mk_obj;
        mk_obj.emplace_back("name", value::string(mk.name));
        mk_obj.emplace_back("position_ticks",
                            value::integer(mk.position_ticks));
        mk_obj.emplace_back("duration_ticks",
                            value::integer(mk.duration_ticks));
        mk_obj.emplace_back("comment", value::string(mk.comment));
        mks_arr.push_back(value::object(std::move(mk_obj)));
      }
      s_obj.emplace_back("markers", value::array(std::move(mks_arr)));
    }

    seqs_arr.push_back(value::object(std::move(s_obj)));
  }
  root.emplace_back("sequences", value::array(std::move(seqs_arr)));

  std::string out;
  pretty_print_json(value::object(std::move(root)), 0, out);
  out.push_back('\n');
  return qcore::result<std::string>::ok(std::move(out));
}

}  // namespace qcore::interchange
