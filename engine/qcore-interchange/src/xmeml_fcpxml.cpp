// qcore::interchange — XMEML (FCP7 XML v4/v5) reader & writer and FCPXML
// (1.9-1.11) reader (ORDER 64 Stages 9 & 10).
#include "qcore/interchange/formats.hpp"

#include <charconv>
#include <cstdint>
#include <map>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "qcore/interchange/errors.hpp"
#include "qcore/interchange/xml_dom.hpp"

namespace qcore::interchange {
namespace {

std::string_view trim_sv(std::string_view sv) noexcept {
  while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' ||
                         sv.front() == '\r' || sv.front() == '\n')) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' ||
                         sv.back() == '\r' || sv.back() == '\n')) {
    sv.remove_suffix(1);
  }
  return sv;
}

std::int64_t parse_i64(std::string_view text, std::int64_t fallback = 0) noexcept {
  const std::string_view trimmed = trim_sv(text);
  if (trimmed.empty()) {
    return fallback;
  }
  std::int64_t val = fallback;
  const auto [ptr, ec] =
      std::from_chars(trimmed.data(), trimmed.data() + trimmed.size(), val);
  if (ec != std::errc{} || ptr != trimmed.data() + trimmed.size()) {
    return fallback;
  }
  return val;
}

rational_rate parse_xmeml_rate(const xml_node* rate_node) noexcept {
  if (rate_node == nullptr) {
    return {24, 1};
  }
  const std::int64_t tb = parse_i64(rate_node->child_text("timebase"), 24);
  const std::string ntsc = rate_node->child_text("ntsc");
  if (ntsc == "TRUE" || ntsc == "true") {
    return {tb * 1000, 1001};
  }
  return {tb > 0 ? tb : 24, 1};
}

// Parses FCPXML rational time like "1001/24000s" or "10s" into exact ticks.
std::int64_t parse_fcpxml_time_ticks(std::string_view text) noexcept {
  std::string_view sv = trim_sv(text);
  if (sv.empty()) {
    return 0;
  }
  if (sv.back() == 's') {
    sv.remove_suffix(1);
  }
  const std::size_t slash = sv.find('/');
  if (slash == std::string_view::npos) {
    return parse_i64(sv, 0) * kTicksPerSecond;
  }
  const std::int64_t num = parse_i64(sv.substr(0, slash), 0);
  const std::int64_t den = parse_i64(sv.substr(slash + 1), 1);
  if (den <= 0) {
    return 0;
  }
  return (num * kTicksPerSecond) / den;
}

}  // namespace

qcore::result<timeline_project> read_xmeml(std::string_view xml) {
  const auto parsed = parse_xml(xml);
  if (!parsed.has_value()) {
    return qcore::result<timeline_project>::err(parsed.error());
  }
  const xml_node& root = parsed.value();
  if (root.tag != "xmeml") {
    return qcore::result<timeline_project>::err(errors::make_error(
        errors::kMalformedXml, "expected <xmeml> root, got <" + root.tag + ">"));
  }

  timeline_project proj;
  proj.source_format = "xmeml";
  if (const std::string* ver = root.attr("version"); ver != nullptr) {
    proj.source_version = *ver;
    if (*ver != "4" && *ver != "5") {
      return qcore::result<timeline_project>::err(errors::make_error(
          errors::kUnsupportedVersion,
          "unsupported xmeml version: " + *ver + " (supported: 4, 5)"));
    }
  } else {
    proj.source_version = "5";
  }

  std::map<std::string, std::size_t> media_by_id;

  // A frame count becomes ticks through the module's one conversion, and a
  // count that does not fit in int64 fails the read instead of landing in the
  // model as a plausible tick.
  const auto set_ticks = [](std::int64_t& field, std::int64_t frames,
                            rational_rate rate) -> qcore::result<void> {
    const auto ticks = frames_to_ticks(frames, rate);
    if (!ticks.has_value()) {
      return qcore::result<void>::err(ticks.error());
    }
    field = ticks.value();
    return qcore::result<void>::ok();
  };

  auto register_file = [&](const xml_node& file_node,
                           rational_rate seq_rate)
      -> qcore::result<std::string> {
    std::string fid;
    if (const std::string* id_attr = file_node.attr("id"); id_attr != nullptr) {
      fid = *id_attr;
    }
    if (fid.empty()) {
      fid = "file-" + std::to_string(proj.media.size() + 1);
    }
    if (media_by_id.find(fid) == media_by_id.end()) {
      media_ref ref;
      ref.id = fid;
      ref.name = file_node.child_text("name");
      ref.path = file_node.child_text("pathurl");
      const std::int64_t dur_frames =
          parse_i64(file_node.child_text("duration"), 0);
      if (const auto converted = set_ticks(ref.duration_ticks, dur_frames, seq_rate);
          !converted.has_value()) {
        return qcore::result<std::string>::err(converted.error());
      }
      media_by_id[fid] = proj.media.size();
      proj.media.push_back(std::move(ref));
      proj.report.record_understood();
    }
    return qcore::result<std::string>::ok(std::move(fid));
  };

  auto parse_sequence_node = [&](const xml_node& seq_node)
      -> qcore::result<void> {
    sequence seq;
    if (const std::string* sid = seq_node.attr("id"); sid != nullptr) {
      seq.id = *sid;
    }
    seq.name = seq_node.child_text("name");
    seq.fps = parse_xmeml_rate(seq_node.find_child("rate"));
    if (const auto converted = set_ticks(
            seq.duration_ticks,
            parse_i64(seq_node.child_text("duration"), 0), seq.fps);
        !converted.has_value()) {
      return qcore::result<void>::err(converted.error());
    }
    proj.report.record_understood();

    for (const xml_node& child : seq_node.children) {
      if (child.tag == "marker") {
        marker m;
        m.name = child.child_text("name");
        m.comment = child.child_text("comment");
        const std::int64_t in_f = parse_i64(child.child_text("in"), 0);
        const std::int64_t out_f = parse_i64(child.child_text("out"), -1);
        if (const auto converted = set_ticks(m.position_ticks, in_f, seq.fps);
            !converted.has_value()) {
          return qcore::result<void>::err(converted.error());
        }
        if (out_f > in_f) {
          if (const auto converted = set_ticks(m.duration_ticks, out_f - in_f, seq.fps);
              !converted.has_value()) {
            return qcore::result<void>::err(converted.error());
          }
        }
        seq.markers.push_back(std::move(m));
        proj.report.record_understood();
      } else if (child.tag == "media") {
        for (const xml_node& group : child.children) {
          if (group.tag != "video" && group.tag != "audio") {
            proj.report.record_dropped(
                {"unsupported_media_group", "sequence/media/" + group.tag,
                 "ignored unknown media group"});
            continue;
          }
          const track_kind kind =
              (group.tag == "video") ? track_kind::video : track_kind::audio;
          std::uint32_t track_idx = 0;
          for (const xml_node& tnode : group.children) {
            if (tnode.tag != "track") {
              continue;
            }
            track tr;
            tr.kind = kind;
            tr.index = track_idx++;
            tr.name = (kind == track_kind::video ? "V" : "A") +
                      std::to_string(tr.index + 1);
            proj.report.record_understood();

            for (const xml_node& item : tnode.children) {
              if (item.tag == "clipitem") {
                clip_item clip;
                if (const std::string* cid = item.attr("id"); cid != nullptr) {
                  clip.id = *cid;
                }
                clip.name = item.child_text("name");
                const rational_rate clip_rate =
                    item.find_child("rate") != nullptr
                        ? parse_xmeml_rate(item.find_child("rate"))
                        : seq.fps;
                if (const auto converted = set_ticks(
                        clip.start_ticks,
                        parse_i64(item.child_text("start"), 0), seq.fps);
                    !converted.has_value()) {
                  return qcore::result<void>::err(converted.error());
                }
                if (const auto converted = set_ticks(
                        clip.end_ticks,
                        parse_i64(item.child_text("end"), 0), seq.fps);
                    !converted.has_value()) {
                  return qcore::result<void>::err(converted.error());
                }
                if (const auto converted = set_ticks(
                        clip.in_ticks,
                        parse_i64(item.child_text("in"), 0), clip_rate);
                    !converted.has_value()) {
                  return qcore::result<void>::err(converted.error());
                }
                if (const auto converted = set_ticks(
                        clip.out_ticks,
                        parse_i64(item.child_text("out"), 0), clip_rate);
                    !converted.has_value()) {
                  return qcore::result<void>::err(converted.error());
                }
                if (const xml_node* fnode = item.find_child("file");
                    fnode != nullptr) {
                  const auto media_id = register_file(*fnode, clip_rate);
                  if (!media_id.has_value()) {
                    return qcore::result<void>::err(media_id.error());
                  }
                  clip.media_id = media_id.value();
                }
                for (const xml_node& cchild : item.children) {
                  if (cchild.tag == "filter") {
                    const xml_node* eff = cchild.find_child("effect");
                    if (eff != nullptr) {
                      effect_ref er;
                      er.id = eff->child_text("effectid");
                      er.name = eff->child_text("name");
                      if (er.id == "timeremap") {
                        proj.report.record_dropped(
                            {"speed_ramp", "clipitem/" + clip.name,
                             "time remapping speed ramp reported, not approximated"});
                      } else {
                        for (const xml_node& pnode : eff->children) {
                          if (pnode.tag == "parameter") {
                            const std::string pname = pnode.child_text("name");
                            const std::string pval = pnode.child_text("value");
                            if (!pname.empty() && !pval.empty()) {
                              char* endp = nullptr;
                              const double d = std::strtod(pval.c_str(), &endp);
                              if (endp != pval.c_str()) {
                                er.numeric_params.push_back(
                                    {pname, d, std::string{}});
                              }
                            }
                          }
                        }
                        clip.effects.push_back(std::move(er));
                        proj.report.record_understood();
                      }
                    }
                  } else if (cchild.tag == "sequence") {
                    proj.report.record_dropped(
                        {"nested_sequence", "clipitem/" + clip.name,
                         "nested sequence reported, not flattened"});
                  }
                }
                tr.clips.push_back(std::move(clip));
                proj.report.record_understood();
              } else if (item.tag == "transitionitem") {
                transition_ref tr_ref;
                if (const xml_node* eff = item.find_child("effect");
                    eff != nullptr) {
                  tr_ref.name = eff->child_text("name");
                }
                const std::int64_t s = parse_i64(item.child_text("start"), 0);
                const std::int64_t e = parse_i64(item.child_text("end"), s);
                if (const auto converted = set_ticks(tr_ref.start_ticks, s, seq.fps);
                    !converted.has_value()) {
                  return qcore::result<void>::err(converted.error());
                }
                if (const auto converted = set_ticks(tr_ref.duration_ticks, e - s, seq.fps);
                    !converted.has_value()) {
                  return qcore::result<void>::err(converted.error());
                }
                tr.transitions.push_back(std::move(tr_ref));
                proj.report.record_understood();
              } else if (item.tag != "enabled" && item.tag != "locked") {
                proj.report.record_dropped(
                    {"unsupported_track_child", tr.name + "/" + item.tag,
                     "unhandled XMEML track child"});
              }
            }
            seq.tracks.push_back(std::move(tr));
          }
        }
      }
    }
    proj.sequences.push_back(std::move(seq));
    return qcore::result<void>::ok();
  };

  for (const xml_node& child : root.children) {
    if (child.tag == "sequence") {
      const auto parsed_sequence = parse_sequence_node(child);
      if (!parsed_sequence.has_value()) {
        return qcore::result<timeline_project>::err(parsed_sequence.error());
      }
    } else if (child.tag == "project") {
      proj.name = child.child_text("name");
      if (const xml_node* kids = child.find_child("children"); kids != nullptr) {
        for (const xml_node& k : kids->children) {
          if (k.tag == "sequence") {
            const auto parsed_sequence = parse_sequence_node(k);
            if (!parsed_sequence.has_value()) {
              return qcore::result<timeline_project>::err(
                  parsed_sequence.error());
            }
          } else {
            proj.report.record_dropped(
                {"project_child", "project/children/" + k.tag,
                 "non-sequence project child reported"});
          }
        }
      }
    } else {
      proj.report.record_dropped(
          {"xmeml_root_child", "xmeml/" + child.tag,
           "unhandled top-level xmeml element"});
    }
  }

  return qcore::result<timeline_project>::ok(std::move(proj));
}

qcore::result<std::string> write_xmeml(const timeline_project& project) {
  std::ostringstream out;
  out << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
  out << "<xmeml version=\"5\">\n";

  std::map<std::string, const media_ref*> media_map;
  for (const media_ref& m : project.media) {
    media_map[m.id] = &m;
  }

  for (const sequence& seq : project.sequences) {
    out << "  <sequence id=\"" << escape_xml(seq.id) << "\">\n";
    out << "    <name>" << escape_xml(seq.name) << "</name>\n";
    out << "    <duration>" << ticks_to_frames(seq.duration_ticks, seq.fps)
        << "</duration>\n";
    const bool ntsc = (seq.fps.den == 1001);
    const std::int64_t tb = ntsc ? (seq.fps.num / 1000) : seq.fps.num;
    out << "    <rate><timebase>" << tb << "</timebase><ntsc>"
        << (ntsc ? "TRUE" : "FALSE") << "</ntsc></rate>\n";
    for (const marker& m : seq.markers) {
      const std::int64_t in_f = ticks_to_frames(m.position_ticks, seq.fps);
      const std::int64_t out_f =
          m.duration_ticks > 0
              ? ticks_to_frames(m.position_ticks + m.duration_ticks, seq.fps)
              : -1;
      out << "    <marker><name>" << escape_xml(m.name) << "</name><comment>"
          << escape_xml(m.comment) << "</comment><in>" << in_f << "</in><out>"
          << out_f << "</out></marker>\n";
    }
    out << "    <media>\n";
    for (const track_kind kind : {track_kind::video, track_kind::audio}) {
      const char* tag = (kind == track_kind::video) ? "video" : "audio";
      out << "      <" << tag << ">\n";
      for (const track& tr : seq.tracks) {
        if (tr.kind != kind) {
          continue;
        }
        out << "        <track>\n";
        for (const clip_item& clip : tr.clips) {
          out << "          <clipitem id=\"" << escape_xml(clip.id) << "\">\n";
          out << "            <name>" << escape_xml(clip.name) << "</name>\n";
          out << "            <start>" << ticks_to_frames(clip.start_ticks, seq.fps)
              << "</start>\n";
          out << "            <end>" << ticks_to_frames(clip.end_ticks, seq.fps)
              << "</end>\n";
          out << "            <in>" << ticks_to_frames(clip.in_ticks, seq.fps)
              << "</in>\n";
          out << "            <out>" << ticks_to_frames(clip.out_ticks, seq.fps)
              << "</out>\n";
          if (!clip.media_id.empty()) {
            out << "            <file id=\"" << escape_xml(clip.media_id) << "\">";
            const auto it = media_map.find(clip.media_id);
            if (it != media_map.end() && it->second != nullptr) {
              out << "<name>" << escape_xml(it->second->name) << "</name>"
                  << "<pathurl>" << escape_xml(it->second->path) << "</pathurl>"
                  << "<duration>"
                  << ticks_to_frames(it->second->duration_ticks, seq.fps)
                  << "</duration>";
            }
            out << "</file>\n";
          }
          for (const effect_ref& er : clip.effects) {
            out << "            <filter><effect><name>" << escape_xml(er.name)
                << "</name><effectid>" << escape_xml(er.id) << "</effectid>";
            for (const effect_param_ref& ep : er.numeric_params) {
              out << "<parameter><name>" << escape_xml(ep.name)
                  << "</name><value>" << ep.value << "</value></parameter>";
            }
            out << "</effect></filter>\n";
          }
          out << "          </clipitem>\n";
        }
        for (const transition_ref& tr_ref : tr.transitions) {
          const std::int64_t s = ticks_to_frames(tr_ref.start_ticks, seq.fps);
          const std::int64_t e =
              ticks_to_frames(tr_ref.start_ticks + tr_ref.duration_ticks, seq.fps);
          out << "          <transitionitem><start>" << s << "</start><end>" << e
              << "</end><effect><name>" << escape_xml(tr_ref.name)
              << "</name></effect></transitionitem>\n";
        }
        out << "        </track>\n";
      }
      out << "      </" << tag << ">\n";
    }
    out << "    </media>\n";
    out << "  </sequence>\n";
  }

  out << "</xmeml>\n";
  return qcore::result<std::string>::ok(out.str());
}

qcore::result<timeline_project> read_fcpxml(std::string_view xml) {
  const auto parsed = parse_xml(xml);
  if (!parsed.has_value()) {
    return qcore::result<timeline_project>::err(parsed.error());
  }
  const xml_node& root = parsed.value();
  if (root.tag != "fcpxml") {
    return qcore::result<timeline_project>::err(errors::make_error(
        errors::kMalformedXml, "expected <fcpxml> root, got <" + root.tag + ">"));
  }
  const std::string* ver = root.attr("version");
  if (ver == nullptr || (*ver != "1.9" && *ver != "1.10" && *ver != "1.11")) {
    return qcore::result<timeline_project>::err(errors::make_error(
        errors::kUnsupportedVersion,
        "unsupported fcpxml version (supported: 1.9, 1.10, 1.11)"));
  }

  timeline_project proj;
  proj.source_format = "fcpxml";
  proj.source_version = *ver;

  std::unordered_map<std::string, rational_rate> format_fps;
  if (const xml_node* resources = root.find_child("resources");
      resources != nullptr) {
    for (const xml_node& r : resources->children) {
      if (r.tag == "format") {
        const auto* id = r.attr("id");
        const auto* fd = r.attr("frameDuration");
        if (id != nullptr && fd != nullptr && !fd->empty()) {
          std::string_view sv = *fd;
          if (!sv.empty() && sv.back() == 's') {
            sv.remove_suffix(1);
          }
          const std::size_t slash = sv.find('/');
          if (slash != std::string_view::npos) {
            const std::int64_t fd_num = parse_i64(sv.substr(0, slash), 0);
            const std::int64_t fd_den = parse_i64(sv.substr(slash + 1), 0);
            if (fd_num > 0 && fd_den > 0) {
              // frameDuration = fd_num / fd_den seconds -> fps = fd_den / fd_num
              format_fps[*id] = rational_rate{fd_den, fd_num};
            }
          }
        }
        proj.report.record_understood();
      } else if (r.tag == "asset") {
        media_ref ref;
        if (const auto* id = r.attr("id"); id != nullptr) {
          ref.id = *id;
        }
        if (const auto* name = r.attr("name"); name != nullptr) {
          ref.name = *name;
        }
        if (const auto* src = r.attr("src"); src != nullptr) {
          ref.path = *src;
        } else if (const xml_node* mr = r.find_child("media-rep");
                   mr != nullptr) {
          if (const auto* msrc = mr->attr("src"); msrc != nullptr) {
            ref.path = *msrc;
          }
        }
        if (const auto* dur = r.attr("duration"); dur != nullptr) {
          ref.duration_ticks = parse_fcpxml_time_ticks(*dur);
        }
        proj.media.push_back(std::move(ref));
        proj.report.record_understood();
      } else {
        proj.report.record_dropped(
            {"fcpxml_resource", "resources/" + r.tag,
             "non-asset resource reported"});
      }
    }
  }

  auto scan_for_sequences = [&](const xml_node& node, auto& self) -> void {
    for (const xml_node& child : node.children) {
      if (child.tag == "sequence") {
        sequence seq;
        seq.id = "seq-" + std::to_string(proj.sequences.size() + 1);
        if (const auto* fmt = child.attr("format"); fmt != nullptr) {
          const auto it = format_fps.find(*fmt);
          if (it != format_fps.end()) {
            seq.fps = it->second;
          }
        }
        if (const auto* dur = child.attr("duration"); dur != nullptr) {
          seq.duration_ticks = parse_fcpxml_time_ticks(*dur);
        }
        track primary;
        primary.kind = track_kind::video;
        primary.index = 0;
        primary.name = "V1";
        if (const xml_node* spine = child.find_child("spine");
            spine != nullptr) {
          for (const xml_node& sitem : spine->children) {
            if (sitem.tag == "asset-clip" || sitem.tag == "clip") {
              clip_item clip;
              if (const auto* name = sitem.attr("name"); name != nullptr) {
                clip.name = *name;
              }
              if (const auto* ref = sitem.attr("ref"); ref != nullptr) {
                clip.media_id = *ref;
              }
              const std::int64_t off =
                  sitem.attr("offset") != nullptr
                      ? parse_fcpxml_time_ticks(*sitem.attr("offset"))
                      : 0;
              const std::int64_t dur =
                  sitem.attr("duration") != nullptr
                      ? parse_fcpxml_time_ticks(*sitem.attr("duration"))
                      : 0;
              const std::int64_t start =
                  sitem.attr("start") != nullptr
                      ? parse_fcpxml_time_ticks(*sitem.attr("start"))
                      : 0;
              clip.start_ticks = off;
              clip.end_ticks = off + dur;
              clip.in_ticks = start;
              clip.out_ticks = start + dur;
              for (const xml_node& sub : sitem.children) {
                if (sub.tag == "marker") {
                  marker mk;
                  if (const auto* val = sub.attr("value"); val != nullptr) {
                    mk.name = *val;
                  }
                  if (const auto* note = sub.attr("note"); note != nullptr) {
                    mk.comment = *note;
                  }
                  if (const auto* ms = sub.attr("start"); ms != nullptr) {
                    mk.position_ticks = parse_fcpxml_time_ticks(*ms);
                  }
                  if (const auto* md = sub.attr("duration"); md != nullptr) {
                    mk.duration_ticks = parse_fcpxml_time_ticks(*md);
                  }
                  seq.markers.push_back(std::move(mk));
                  proj.report.record_understood();
                }
              }
              primary.clips.push_back(std::move(clip));
              proj.report.record_understood();
            } else if (sitem.tag == "gap") {
              proj.report.record_understood();
            } else if (sitem.tag == "transition") {
              transition_ref tr_ref;
              if (const auto* name = sitem.attr("name"); name != nullptr) {
                tr_ref.name = *name;
              }
              if (const auto* off = sitem.attr("offset"); off != nullptr) {
                tr_ref.start_ticks = parse_fcpxml_time_ticks(*off);
              }
              if (const auto* dur = sitem.attr("duration"); dur != nullptr) {
                tr_ref.duration_ticks = parse_fcpxml_time_ticks(*dur);
              }
              primary.transitions.push_back(std::move(tr_ref));
              proj.report.record_understood();
            } else {
              proj.report.record_dropped(
                  {"fcpxml_spine_item", "spine/" + sitem.tag,
                   "unhandled spine item reported"});
            }
          }
        }
        seq.tracks.push_back(std::move(primary));
        proj.sequences.push_back(std::move(seq));
        proj.report.record_understood();
      } else {
        self(child, self);
      }
    }
  };
  scan_for_sequences(root, scan_for_sequences);

  return qcore::result<timeline_project>::ok(std::move(proj));
}

}  // namespace qcore::interchange
