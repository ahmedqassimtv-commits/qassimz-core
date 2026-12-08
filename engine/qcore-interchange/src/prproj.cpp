// qcore::interchange::prproj — read-only Premiere Pro .prproj reader
// (ORDER 64 Stage 12).
//
// Security and integrity properties:
//   - Validates gzip header (magic, deflate method, flags) before inflating.
//   - Caps uncompressed output at kMaxPrprojUncompressedBytes (64 MiB).
//   - Verifies both the 8-byte gzip trailer CRC-32 and ISIZE BEFORE passing
//     bytes to the XML parser.
//   - Refuses PremiereData Version > kMaxSupportedPrprojVersion.
//   - Resolves the flat ObjectID / ObjectUID graph and records unknown
//     classes and opaque binary/base64 payloads in report.dropped.
#include "qcore/interchange/formats.hpp"

#include <algorithm>
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <zlib.h>

#include "qcore/interchange/errors.hpp"
#include "qcore/interchange/xml_dom.hpp"

namespace qcore::interchange {
namespace {

using qcore::interchange::errors::make_error;

[[nodiscard]] std::uint32_t read_le32(std::span<const std::uint8_t> buf,
                                      std::size_t off) noexcept {
  return static_cast<std::uint32_t>(buf[off]) |
         (static_cast<std::uint32_t>(buf[off + 1]) << 8U) |
         (static_cast<std::uint32_t>(buf[off + 2]) << 16U) |
         (static_cast<std::uint32_t>(buf[off + 3]) << 24U);
}

[[nodiscard]] std::uint16_t read_le16(std::span<const std::uint8_t> buf,
                                      std::size_t off) noexcept {
  return static_cast<std::uint16_t>(
      static_cast<std::uint16_t>(buf[off]) |
      static_cast<std::uint16_t>(static_cast<std::uint16_t>(buf[off + 1]) << 8U));
}

[[nodiscard]] qcore::result<std::string> gunzip_verified(
    std::span<const std::uint8_t> gz) {
  // Minimum gzip stream: 10-byte header + 2-byte empty deflate + 8-byte trailer
  if (gz.size() < 20) {
    return qcore::result<std::string>::err(make_error(errors::kMalformedContainer,
                      "prproj: input too small to be a valid gzip container (" +
                          std::to_string(gz.size()) + " bytes)"));
  }
  if (gz[0] != 0x1FU || gz[1] != 0x8BU) {
    return qcore::result<std::string>::err(make_error(errors::kMalformedContainer,
                      "prproj: missing gzip magic bytes (expected 0x1F 0x8B)"));
  }
  if (gz[2] != 8U) {
    return qcore::result<std::string>::err(make_error(errors::kMalformedContainer,
                      "prproj: unsupported gzip compression method " +
                          std::to_string(gz[2]) + " (expected 8 = deflate)"));
  }

  const std::uint8_t flg = gz[3];
  if ((flg & 0xE0U) != 0U) {
    return qcore::result<std::string>::err(make_error(errors::kMalformedContainer,
                      "prproj: reserved gzip header flags set"));
  }

  std::size_t pos = 10;
  const std::size_t trailer_start = gz.size() - 8;

  // FEXTRA
  if ((flg & 0x04U) != 0U) {
    if (pos + 2 > trailer_start) {
      return qcore::result<std::string>::err(make_error(errors::kMalformedContainer,
                        "prproj: truncated gzip FEXTRA length"));
    }
    const std::uint16_t xlen = read_le16(gz, pos);
    pos += 2;
    if (pos + xlen > trailer_start) {
      return qcore::result<std::string>::err(make_error(errors::kMalformedContainer,
                        "prproj: truncated gzip FEXTRA payload"));
    }
    pos += xlen;
  }

  // FNAME (zero-terminated)
  if ((flg & 0x08U) != 0U) {
    while (pos < trailer_start && gz[pos] != 0U) {
      ++pos;
    }
    if (pos >= trailer_start) {
      return qcore::result<std::string>::err(make_error(errors::kMalformedContainer,
                        "prproj: unterminated gzip FNAME field"));
    }
    ++pos;
  }

  // FCOMMENT (zero-terminated)
  if ((flg & 0x10U) != 0U) {
    while (pos < trailer_start && gz[pos] != 0U) {
      ++pos;
    }
    if (pos >= trailer_start) {
      return qcore::result<std::string>::err(make_error(errors::kMalformedContainer,
                        "prproj: unterminated gzip FCOMMENT field"));
    }
    ++pos;
  }

  // FHCRC
  if ((flg & 0x02U) != 0U) {
    if (pos + 2 > trailer_start) {
      return qcore::result<std::string>::err(make_error(errors::kMalformedContainer,
                        "prproj: truncated gzip FHCRC field"));
    }
    pos += 2;
  }

  if (pos >= trailer_start) {
    return qcore::result<std::string>::err(make_error(errors::kMalformedContainer,
                      "prproj: empty deflate payload in gzip container"));
  }

  z_stream zs{};
  if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
    return qcore::result<std::string>::err(make_error(errors::kInternal,
                      "prproj: zlib inflateInit2 failed"));
  }

  std::string out;
  out.reserve(std::min<std::size_t>(gz.size() * 4, 1024ULL * 1024ULL));

  const std::size_t compressed_len = trailer_start - pos;
  std::size_t input_offset = 0;
  std::uint8_t chunk[16384];
  int zret = Z_OK;

  while (zret != Z_STREAM_END) {
    if (zs.avail_in == 0) {
      const std::size_t remaining = compressed_len - input_offset;
      if (remaining == 0) {
        inflateEnd(&zs);
        return qcore::result<std::string>::err(make_error(errors::kMalformedContainer,
                          "prproj: truncated deflate stream before Z_STREAM_END"));
      }
      const std::size_t feed = std::min<std::size_t>(
          remaining, static_cast<std::size_t>(0x40000000U));
      zs.next_in = const_cast<Bytef*>(
          reinterpret_cast<const Bytef*>(gz.data() + pos + input_offset));
      zs.avail_in = static_cast<uInt>(feed);
      input_offset += feed;
    }

    zs.next_out = chunk;
    zs.avail_out = static_cast<uInt>(sizeof(chunk));
    zret = inflate(&zs, Z_NO_FLUSH);
    if (zret != Z_OK && zret != Z_STREAM_END) {
      inflateEnd(&zs);
      return qcore::result<std::string>::err(make_error(errors::kMalformedContainer,
                        "prproj: zlib inflate failed with code " +
                            std::to_string(zret)));
    }
    const std::size_t produced = sizeof(chunk) - zs.avail_out;
    if (out.size() + produced > kMaxPrprojUncompressedBytes) {
      inflateEnd(&zs);
      return qcore::result<std::string>::err(make_error(errors::kLimitExceeded,
                        "prproj: uncompressed payload exceeds limit of " +
                            std::to_string(kMaxPrprojUncompressedBytes) +
                            " bytes"));
    }
    out.append(reinterpret_cast<const char*>(chunk), produced);
  }

  inflateEnd(&zs);

  // Verify CRC-32 and ISIZE against the 8-byte gzip trailer BEFORE XML parsing.
  const std::uint32_t expected_crc = read_le32(gz, trailer_start);
  const std::uint32_t expected_isize = read_le32(gz, trailer_start + 4);

  uLong computed_crc = crc32(0L, Z_NULL, 0);
  std::size_t crc_off = 0;
  while (crc_off < out.size()) {
    const std::size_t step = std::min<std::size_t>(
        out.size() - crc_off, static_cast<std::size_t>(0x40000000U));
    computed_crc = crc32(
        computed_crc,
        reinterpret_cast<const Bytef*>(out.data() + crc_off),
        static_cast<uInt>(step));
    crc_off += step;
  }

  if (static_cast<std::uint32_t>(computed_crc) != expected_crc) {
    return qcore::result<std::string>::err(make_error(errors::kCrcMismatch,
                      "prproj: gzip CRC-32 mismatch (expected 0x" +
                          std::to_string(expected_crc) + ", computed 0x" +
                          std::to_string(static_cast<std::uint32_t>(computed_crc)) +
                          ")"));
  }

  const auto computed_isize =
      static_cast<std::uint32_t>(out.size() & 0xFFFFFFFFULL);
  if (computed_isize != expected_isize) {
    return qcore::result<std::string>::err(make_error(errors::kSizeMismatch,
                      "prproj: gzip uncompressed ISIZE mismatch (expected " +
                          std::to_string(expected_isize) + ", got " +
                          std::to_string(computed_isize) + ")"));
  }

  return qcore::result<std::string>::ok(std::move(out));
}

[[nodiscard]] bool parse_i64(std::string_view sv, std::int64_t& out) noexcept {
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
  if (sv.empty()) {
    return false;
  }
  const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), out);
  return ec == std::errc{} && ptr == sv.data() + sv.size();
}

[[nodiscard]] rational_rate fps_from_frame_duration_ticks(
    std::int64_t ticks_per_frame) noexcept {
  if (ticks_per_frame <= 0) {
    return rational_rate{24, 1};
  }
  // Exact Premiere standard frame durations:
  // 23.976 = 10594584000, 24 = 10584000000, 25 = 10160640000,
  // 29.97 = 8475667200, 30 = 8467200000, 50 = 5080320000,
  // 59.94 = 4237833600, 60 = 4233600000
  if (ticks_per_frame == 10594584000LL) {
    return rational_rate{24000, 1001};
  }
  if (ticks_per_frame == 8475667200LL) {
    return rational_rate{30000, 1001};
  }
  if (ticks_per_frame == 4237833600LL) {
    return rational_rate{60000, 1001};
  }
  if (kTicksPerSecond % ticks_per_frame == 0) {
    return rational_rate{kTicksPerSecond / ticks_per_frame, 1};
  }
  return rational_rate{kTicksPerSecond, ticks_per_frame};
}

struct object_index {
  std::unordered_map<std::string, const xml_node*> by_id;
  std::unordered_map<std::string, const xml_node*> by_uid;

  [[nodiscard]] const xml_node* resolve(const xml_node* ref_node) const {
    if (ref_node == nullptr) {
      return nullptr;
    }
    if (const std::string* id = ref_node->attr("ObjectRef"); id != nullptr) {
      const auto it = by_id.find(*id);
      return it != by_id.end() ? it->second : nullptr;
    }
    if (const std::string* uid = ref_node->attr("ObjectURef"); uid != nullptr) {
      const auto it = by_uid.find(*uid);
      return it != by_uid.end() ? it->second : nullptr;
    }
    return nullptr;
  }
};

// Recursively collect numeric AudioComponentParam / VideoComponentParam
// objects referenced from a clip track item's ComponentOwner chain.
void collect_clip_effects(const xml_node& item_node,
                          const object_index& index,
                          clip_item& clip,
                          import_report& report) {
  const xml_node* cti = item_node.find_child("ClipTrackItem");
  if (cti == nullptr) {
    return;
  }
  const xml_node* owner = cti->find_child("ComponentOwner");
  if (owner == nullptr) {
    return;
  }
  const xml_node* comps_ref = owner->find_child("Components");
  const xml_node* comp_chain = index.resolve(comps_ref);
  if (comp_chain == nullptr) {
    return;
  }
  const xml_node* inner = comp_chain->find_child("ComponentChain");
  const xml_node* comps = (inner != nullptr) ? inner->find_child("Components")
                                             : comp_chain->find_child("Components");
  if (comps == nullptr) {
    return;
  }
  for (const xml_node& comp_entry : comps->children) {
    const xml_node* comp_obj = index.resolve(&comp_entry);
    if (comp_obj == nullptr) {
      continue;
    }
    const xml_node* comp_base = comp_obj->find_child("Component");
    if (comp_base == nullptr) {
      continue;
    }
    effect_ref eff;
    if (const std::string* oid = comp_obj->attr("ObjectID"); oid != nullptr) {
      eff.id = *oid;
    }
    eff.name = comp_base->child_text("DisplayName");
    if (eff.name.empty()) {
      eff.name = comp_obj->tag;
    }
    const std::string bypass = comp_base->child_text("Bypass");
    eff.enabled = (bypass != "true");

    if (const xml_node* params = comp_base->find_child("Params");
        params != nullptr) {
      for (const xml_node& p_entry : params->children) {
        const xml_node* p_obj = index.resolve(&p_entry);
        if (p_obj == nullptr) {
          continue;
        }
        if (p_obj->tag == "AudioComponentParam" ||
            p_obj->tag == "VideoComponentParam") {
          const std::string pname = p_obj->child_text("Name");
          const std::string cur = p_obj->child_text("CurrentValue");
          if (!pname.empty() && !cur.empty()) {
            char* endp = nullptr;
            const double val = std::strtod(cur.c_str(), &endp);
            if (endp != cur.c_str()) {
              eff.numeric_params.push_back(
                  effect_param_ref{.name = pname, .value = val});
              report.record_understood();
            }
          }
        }
      }
    }
    if (!eff.numeric_params.empty() || !eff.name.empty()) {
      clip.effects.push_back(std::move(eff));
      report.record_understood();
    }
  }
}

void resolve_subclip_media(const xml_node& cti,
                           const object_index& index,
                           clip_item& clip) {
  const xml_node* subclip_node = index.resolve(cti.find_child("SubClip"));
  if (subclip_node == nullptr) {
    return;
  }
  const std::string sc_name = subclip_node->child_text("Name");
  if (!sc_name.empty()) {
    clip.name = sc_name;
  }
  const xml_node* clip_node = index.resolve(subclip_node->find_child("Clip"));
  if (clip_node == nullptr) {
    return;
  }
  const xml_node* base_clip = clip_node->find_child("Clip");
  if (base_clip == nullptr) {
    return;
  }
  std::int64_t val = 0;
  if (parse_i64(base_clip->child_text("InPoint"), val)) {
    clip.in_ticks = val;
  }
  if (parse_i64(base_clip->child_text("OutPoint"), val)) {
    clip.out_ticks = val;
  }
  const xml_node* source_node = index.resolve(base_clip->find_child("Source"));
  if (source_node == nullptr) {
    return;
  }
  const xml_node* ms = source_node->find_child("MediaSource");
  if (ms == nullptr) {
    return;
  }
  const xml_node* media_ref_el = ms->find_child("Media");
  if (media_ref_el != nullptr) {
    if (const std::string* uid = media_ref_el->attr("ObjectURef");
        uid != nullptr) {
      clip.media_id = *uid;
    } else if (const std::string* id = media_ref_el->attr("ObjectRef");
               id != nullptr) {
      clip.media_id = *id;
    }
  }
}

[[nodiscard]] bool is_known_prproj_root_tag(std::string_view tag) noexcept {
  return tag == "Project" || tag == "Sequence" || tag == "VideoTrackGroup" ||
         tag == "AudioTrackGroup" || tag == "VideoClipTrack" ||
         tag == "AudioClipTrack" || tag == "VideoClipTrackItem" ||
         tag == "AudioClipTrackItem" || tag == "Media" || tag == "SubClip" ||
         tag == "VideoClip" || tag == "AudioClip" || tag == "MasterClip" ||
         tag == "VideoMediaSource" || tag == "AudioMediaSource" ||
         tag == "VideoComponentChain" || tag == "AudioComponentChain" ||
         tag == "VideoFilterComponent" || tag == "AudioFilterComponent" ||
         tag == "AudioComponentParam" || tag == "VideoComponentParam";
}

}  // namespace

qcore::result<timeline_project> read_prproj(
    std::span<const std::uint8_t> gzip_bytes) {
  const auto xml_str = gunzip_verified(gzip_bytes);
  if (!xml_str.has_value()) {
    return qcore::result<timeline_project>::err(xml_str.error());
  }

  const auto parsed_xml = parse_xml(xml_str.value());
  if (!parsed_xml.has_value()) {
    return qcore::result<timeline_project>::err(parsed_xml.error());
  }

  const xml_node& root = parsed_xml.value();
  if (root.tag != "PremiereData") {
    return qcore::result<timeline_project>::err(make_error(errors::kMalformedXml,
                      "prproj: expected root <PremiereData>, got <" + root.tag +
                          ">"));
  }

  const std::string* ver_attr = root.attr("Version");
  if (ver_attr == nullptr || ver_attr->empty()) {
    return qcore::result<timeline_project>::err(make_error(errors::kMissingField,
                      "prproj: <PremiereData> missing Version attribute"));
  }
  std::int64_t ver_num = 0;
  if (!parse_i64(*ver_attr, ver_num) || ver_num < 1) {
    return qcore::result<timeline_project>::err(make_error(errors::kUnsupportedVersion,
                      "prproj: invalid PremiereData Version '" + *ver_attr + "'"));
  }
  if (static_cast<std::uint32_t>(ver_num) > kMaxSupportedPrprojVersion) {
    return qcore::result<timeline_project>::err(make_error(errors::kUnsupportedVersion,
                      "prproj: PremiereData Version " + *ver_attr +
                          " is newer than supported version " +
                          std::to_string(kMaxSupportedPrprojVersion)));
  }

  timeline_project project;
  project.source_format = "prproj";
  project.source_version = *ver_attr;
  project.report.record_understood();

  // Build flat ObjectID / ObjectUID index across root children.
  object_index index;
  index.by_id.reserve(root.children.size());
  index.by_uid.reserve(root.children.size());

  std::unordered_set<std::string> reported_unknown_tags;

  for (const xml_node& child : root.children) {
    if (const std::string* oid = child.attr("ObjectID"); oid != nullptr) {
      index.by_id[*oid] = &child;
    }
    if (const std::string* ouid = child.attr("ObjectUID"); ouid != nullptr) {
      index.by_uid[*ouid] = &child;
    }

    if (!is_known_prproj_root_tag(child.tag)) {
      if (reported_unknown_tags.insert(child.tag).second) {
        project.report.record_dropped(import_finding{
            .kind = "prproj_unknown_class",
            .location = "PremiereData/" + child.tag,
            .detail = "unsupported Premiere object class '" + child.tag + "'",
        });
      }
    }

    // Report opaque base64/binary blobs carried inside root objects.
    for (const xml_node& sub : child.children) {
      if (const std::string* enc = sub.attr("Encoding");
          enc != nullptr && *enc == "base64") {
        project.report.record_dropped(import_finding{
            .kind = "prproj_opaque_blob",
            .location = child.tag + "/" + sub.tag,
            .detail = "opaque base64 Premiere blob is not decoded",
        });
      }
    }
  }

  // Extract Media objects.
  for (const xml_node& child : root.children) {
    if (child.tag != "Media") {
      continue;
    }
    media_ref m;
    if (const std::string* uid = child.attr("ObjectUID"); uid != nullptr) {
      m.id = *uid;
    } else if (const std::string* id = child.attr("ObjectID"); id != nullptr) {
      m.id = *id;
    }
    m.name = child.child_text("Title");
    m.path = child.child_text("ActualMediaFilePath");
    if (m.path.empty()) {
      m.path = child.child_text("FilePath");
    }
    project.media.push_back(std::move(m));
    project.report.record_understood();
  }

  // Extract Sequences and resolve TrackGroups -> Tracks -> ClipTrackItems.
  for (const xml_node& seq_node : root.children) {
    if (seq_node.tag != "Sequence") {
      continue;
    }
    sequence seq;
    if (const std::string* uid = seq_node.attr("ObjectUID"); uid != nullptr) {
      seq.id = *uid;
    } else if (const std::string* id = seq_node.attr("ObjectID"); id != nullptr) {
      seq.id = *id;
    }
    seq.name = seq_node.child_text("Name");
    if (project.name.empty()) {
      project.name = seq.name;
    }
    project.report.record_understood();

    const xml_node* tgs = seq_node.find_child("TrackGroups");
    if (tgs != nullptr) {
      std::uint32_t video_track_idx = 0;
      std::uint32_t audio_track_idx = 0;

      for (const xml_node& tg_pair : tgs->children) {
        if (tg_pair.tag != "TrackGroup") {
          continue;
        }
        const xml_node* second = tg_pair.find_child("Second");
        const xml_node* tg_obj = index.resolve(second);
        if (tg_obj == nullptr) {
          continue;
        }

        const bool is_video_group = (tg_obj->tag == "VideoTrackGroup");
        const bool is_audio_group = (tg_obj->tag == "AudioTrackGroup");
        if (!is_video_group && !is_audio_group) {
          continue;
        }

        const xml_node* tg_inner = tg_obj->find_child("TrackGroup");
        if (tg_inner == nullptr) {
          continue;
        }

        if (is_video_group) {
          std::int64_t frame_dur = 0;
          if (parse_i64(tg_inner->child_text("FrameRate"), frame_dur) &&
              frame_dur > 0) {
            seq.fps = fps_from_frame_duration_ticks(frame_dur);
          }
        }

        const xml_node* tracks_el = tg_inner->find_child("Tracks");
        if (tracks_el == nullptr) {
          continue;
        }

        for (const xml_node& trk_ref : tracks_el->children) {
          const xml_node* trk_obj = index.resolve(&trk_ref);
          if (trk_obj == nullptr) {
            continue;
          }
          track trk;
          trk.kind = is_audio_group ? track_kind::audio : track_kind::video;
          trk.index = is_audio_group ? audio_track_idx++ : video_track_idx++;
          trk.name = (is_audio_group ? "A" : "V") + std::to_string(trk.index + 1);

          const xml_node* clip_track = trk_obj->find_child("ClipTrack");
          if (clip_track != nullptr) {
            const xml_node* clip_items = clip_track->find_child("ClipItems");
            if (clip_items != nullptr) {
              const xml_node* track_items = clip_items->find_child("TrackItems");
              if (track_items != nullptr) {
                for (const xml_node& ti_ref : track_items->children) {
                  const xml_node* item_obj = index.resolve(&ti_ref);
                  if (item_obj == nullptr) {
                    continue;
                  }
                  const xml_node* cti = item_obj->find_child("ClipTrackItem");
                  if (cti == nullptr) {
                    continue;
                  }
                  const xml_node* ti = cti->find_child("TrackItem");
                  if (ti == nullptr) {
                    continue;
                  }

                  clip_item clip;
                  if (const std::string* oid = item_obj->attr("ObjectID");
                      oid != nullptr) {
                    clip.id = *oid;
                  }
                  std::int64_t start_v = 0;
                  std::int64_t end_v = 0;
                  if (parse_i64(ti->child_text("Start"), start_v)) {
                    clip.start_ticks = start_v;
                  }
                  if (parse_i64(ti->child_text("End"), end_v)) {
                    clip.end_ticks = end_v;
                  }
                  seq.duration_ticks = std::max(seq.duration_ticks, clip.end_ticks);

                  resolve_subclip_media(*cti, index, clip);
                  collect_clip_effects(*item_obj, index, clip, project.report);
                  if (clip.name.empty()) {
                    clip.name = "Clip " + clip.id;
                  }

                  trk.clips.push_back(std::move(clip));
                  project.report.record_understood();
                }
              }
            }
          }

          seq.tracks.push_back(std::move(trk));
          project.report.record_understood();
        }
      }
    }

    project.sequences.push_back(std::move(seq));
  }

  return qcore::result<timeline_project>::ok(std::move(project));
}

}  // namespace qcore::interchange
