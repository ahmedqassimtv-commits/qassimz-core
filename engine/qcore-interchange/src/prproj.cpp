// qcore::interchange::prproj — Premiere Pro .prproj reader, lossless
// round-trip editor, and fresh .prproj writer (ORDER 64 Stage 12 + edit).
//
// Security and integrity properties:
//   - Validates gzip header (magic, deflate method, flags) before inflating.
//   - Caps uncompressed output at kMaxPrprojUncompressedBytes (64 MiB).
//   - Verifies both the 8-byte gzip trailer CRC-32 and ISIZE BEFORE passing
//     bytes to the XML parser.
//   - Accepts any PremiereData Version from 1 upward: a version newer than
//     kMaxSupportedPrprojVersion is parsed for everything this reader knows and
//     recorded in report.dropped, never refused (the owner's decision 4).
//   - Resolves the flat ObjectID / ObjectUID graph, maps known Premiere
//     Lumetri Color parameters into clip.color_preset_json, and records
//     unknown classes and opaque binary/base64 payloads in report.dropped.
//   - Effect parameter values are the one place a value crosses a double:
//     effect_param_ref::value is a double by the model's design, so a
//     parameter stated above 2^53 would round if it were written. Two bounds
//     keep that harmless today: the writer never rewrites a value the user did
//     not change (text_states_number compares the parsed numbers, so an
//     unchanged value produces no edit and the file stays byte-identical), and
//     a parameter whose element states a keyframe list is refused outright
//     (prproj_keyframes_not_modelled). Ticks never take that path: they are
//     read with from_chars into std::int64_t and written with std::to_string.
//   - On write_prproj(): if project.preserved_prproj_xml is present, collects
//     an edit list against the preserved source and splices it in, so every
//     byte the model does not own is returned unchanged - including bytes this
//     reader does not understand. A save with no edits returns the original
//     gzip container unchanged. Otherwise constructs a clean
//     <PremiereData Version="3"> graph from scratch. Either way the container
//     is a verified RFC-1952 gzip with exact CRC-32 and ISIZE.
#include "qcore/interchange/formats.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <zlib.h>

#include "qcore/interchange/errors.hpp"
#include "qcore/interchange/prproj_model.hpp"
#include "qcore/interchange/xml_dom.hpp"
#include "qcore/json/json.hpp"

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

void append_le32(std::vector<std::uint8_t>& out, std::uint32_t val) {
  out.push_back(static_cast<std::uint8_t>(val & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((val >> 8U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((val >> 16U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((val >> 24U) & 0xFFU));
}

[[nodiscard]] std::uint32_t compute_crc32(std::string_view data) noexcept {
  uLong crc = crc32(0L, Z_NULL, 0);
  std::size_t off = 0;
  while (off < data.size()) {
    const std::size_t step = std::min<std::size_t>(
        data.size() - off, static_cast<std::size_t>(0x40000000U));
    crc = crc32(crc,
                reinterpret_cast<const Bytef*>(data.data() + off),
                static_cast<uInt>(step));
    off += step;
  }
  return static_cast<std::uint32_t>(crc);
}

[[nodiscard]] qcore::result<std::string> gunzip_verified(
    std::span<const std::uint8_t> gz) {
  if (gz.size() < 20) {
    return qcore::result<std::string>::err(make_error(
        errors::kMalformedContainer,
        "prproj: input too small to be a valid gzip container (" +
            std::to_string(gz.size()) + " bytes)"));
  }
  if (gz[0] != 0x1FU || gz[1] != 0x8BU) {
    return qcore::result<std::string>::err(make_error(
        errors::kMalformedContainer,
        "prproj: missing gzip magic bytes (expected 0x1F 0x8B)"));
  }
  if (gz[2] != 8U) {
    return qcore::result<std::string>::err(make_error(
        errors::kMalformedContainer,
        "prproj: unsupported gzip compression method " +
            std::to_string(gz[2]) + " (expected 8 = deflate)"));
  }

  const std::uint8_t flg = gz[3];
  if ((flg & 0xE0U) != 0U) {
    return qcore::result<std::string>::err(make_error(
        errors::kMalformedContainer,
        "prproj: reserved gzip header flags set"));
  }

  std::size_t pos = 10;
  const std::size_t trailer_start = gz.size() - 8;

  if ((flg & 0x04U) != 0U) {
    if (pos + 2 > trailer_start) {
      return qcore::result<std::string>::err(make_error(
          errors::kMalformedContainer,
          "prproj: truncated gzip FEXTRA length"));
    }
    const std::uint16_t xlen = read_le16(gz, pos);
    pos += 2;
    if (pos + xlen > trailer_start) {
      return qcore::result<std::string>::err(make_error(
          errors::kMalformedContainer,
          "prproj: truncated gzip FEXTRA payload"));
    }
    pos += xlen;
  }

  if ((flg & 0x08U) != 0U) {
    while (pos < trailer_start && gz[pos] != 0U) {
      ++pos;
    }
    if (pos >= trailer_start) {
      return qcore::result<std::string>::err(make_error(
          errors::kMalformedContainer,
          "prproj: unterminated gzip FNAME field"));
    }
    ++pos;
  }

  if ((flg & 0x10U) != 0U) {
    while (pos < trailer_start && gz[pos] != 0U) {
      ++pos;
    }
    if (pos >= trailer_start) {
      return qcore::result<std::string>::err(make_error(
          errors::kMalformedContainer,
          "prproj: unterminated gzip FCOMMENT field"));
    }
    ++pos;
  }

  if ((flg & 0x02U) != 0U) {
    if (pos + 2 > trailer_start) {
      return qcore::result<std::string>::err(make_error(
          errors::kMalformedContainer,
          "prproj: truncated gzip FHCRC field"));
    }
    pos += 2;
  }

  if (pos >= trailer_start) {
    return qcore::result<std::string>::err(make_error(
        errors::kMalformedContainer,
        "prproj: empty deflate payload in gzip container"));
  }

  z_stream zs{};
  if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) {
    return qcore::result<std::string>::err(make_error(
        errors::kInternal, "prproj: zlib inflateInit2 failed"));
  }

  std::string out;
  out.reserve(std::min<std::size_t>(gz.size() * 4, 1024ULL * 1024ULL));

  const std::size_t compressed_len = trailer_start - pos;
  std::size_t input_offset = 0;
  // Heap-allocated scratch buffer keeps stack usage well below MSVC C6262.
  std::vector<std::uint8_t> chunk(16384);
  int zret = Z_OK;

  while (zret != Z_STREAM_END) {
    if (zs.avail_in == 0) {
      const std::size_t remaining = compressed_len - input_offset;
      if (remaining == 0) {
        inflateEnd(&zs);
        return qcore::result<std::string>::err(make_error(
            errors::kMalformedContainer,
            "prproj: truncated deflate stream before Z_STREAM_END"));
      }
      const std::size_t feed = std::min<std::size_t>(
          remaining, static_cast<std::size_t>(0x40000000U));
      zs.next_in = const_cast<Bytef*>(
          reinterpret_cast<const Bytef*>(gz.data() + pos + input_offset));
      zs.avail_in = static_cast<uInt>(feed);
      input_offset += feed;
    }

    zs.next_out = chunk.data();
    zs.avail_out = static_cast<uInt>(chunk.size());
    zret = inflate(&zs, Z_NO_FLUSH);
    if (zret != Z_OK && zret != Z_STREAM_END) {
      inflateEnd(&zs);
      return qcore::result<std::string>::err(make_error(
          errors::kMalformedContainer,
          "prproj: zlib inflate failed with code " + std::to_string(zret)));
    }
    const std::size_t produced = chunk.size() - zs.avail_out;
    if (out.size() + produced > kMaxPrprojUncompressedBytes) {
      inflateEnd(&zs);
      return qcore::result<std::string>::err(make_error(
          errors::kLimitExceeded,
          "prproj: uncompressed payload exceeds limit of " +
              std::to_string(kMaxPrprojUncompressedBytes) + " bytes"));
    }
    out.append(reinterpret_cast<const char*>(chunk.data()), produced);
  }

  inflateEnd(&zs);

  const std::uint32_t expected_crc = read_le32(gz, trailer_start);
  const std::uint32_t expected_isize = read_le32(gz, trailer_start + 4);
  const std::uint32_t computed_crc = compute_crc32(out);
  if (computed_crc != expected_crc) {
    return qcore::result<std::string>::err(make_error(
        errors::kCrcMismatch,
        "prproj: gzip CRC-32 mismatch (expected " +
            std::to_string(expected_crc) + ", computed " +
            std::to_string(computed_crc) + ")"));
  }

  const auto computed_isize =
      static_cast<std::uint32_t>(out.size() & 0xFFFFFFFFULL);
  if (computed_isize != expected_isize) {
    return qcore::result<std::string>::err(make_error(
        errors::kSizeMismatch,
        "prproj: gzip uncompressed ISIZE mismatch (expected " +
            std::to_string(expected_isize) + ", got " +
            std::to_string(computed_isize) + ")"));
  }

  return qcore::result<std::string>::ok(std::move(out));
}

[[nodiscard]] qcore::result<std::vector<std::uint8_t>> gzip_compress(
    std::string_view data) {
  if (data.size() > kMaxPrprojUncompressedBytes) {
    return qcore::result<std::vector<std::uint8_t>>::err(make_error(
        errors::kLimitExceeded,
        "prproj: payload to compress exceeds kMaxPrprojUncompressedBytes"));
  }

  z_stream zs{};
  if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8,
                   Z_DEFAULT_STRATEGY) != Z_OK) {
    return qcore::result<std::vector<std::uint8_t>>::err(make_error(
        errors::kInternal, "prproj: zlib deflateInit2 failed"));
  }

  std::vector<std::uint8_t> out;
  out.reserve(data.size() / 4 + 64);
  // RFC-1952 10-byte gzip header: magic, CM=8 (deflate), FLG=0, MTIME=0,
  // XFL=0, OS=255 (unknown).
  const std::uint8_t header[10] = {0x1FU, 0x8BU, 8U, 0U, 0U,
                                   0U,    0U,    0U, 0U, 255U};
  out.insert(out.end(), std::begin(header), std::end(header));

  std::vector<std::uint8_t> chunk(16384);
  std::size_t input_offset = 0;
  int zret = Z_OK;

  while (zret != Z_STREAM_END) {
    if (zs.avail_in == 0 && input_offset < data.size()) {
      const std::size_t feed = std::min<std::size_t>(
          data.size() - input_offset, static_cast<std::size_t>(0x40000000U));
      zs.next_in = const_cast<Bytef*>(
          reinterpret_cast<const Bytef*>(data.data() + input_offset));
      zs.avail_in = static_cast<uInt>(feed);
      input_offset += feed;
    }
    const int flush = (input_offset >= data.size()) ? Z_FINISH : Z_NO_FLUSH;
    zs.next_out = chunk.data();
    zs.avail_out = static_cast<uInt>(chunk.size());
    zret = deflate(&zs, flush);
    if (zret != Z_OK && zret != Z_STREAM_END && zret != Z_BUF_ERROR) {
      deflateEnd(&zs);
      return qcore::result<std::vector<std::uint8_t>>::err(make_error(
          errors::kInternal,
          "prproj: zlib deflate failed with code " + std::to_string(zret)));
    }
    const std::size_t produced = chunk.size() - zs.avail_out;
    out.insert(out.end(), chunk.data(), chunk.data() + produced);
  }

  deflateEnd(&zs);

  append_le32(out, compute_crc32(data));
  append_le32(out, static_cast<std::uint32_t>(data.size() & 0xFFFFFFFFULL));
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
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

[[nodiscard]] std::int64_t frame_duration_ticks_from_fps(
    rational_rate fps) noexcept {
  if (fps.num <= 0 || fps.den <= 0) {
    return 10584000000LL;  // 24 fps
  }
  return (kTicksPerSecond * fps.den) / fps.num;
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

struct mutable_object_index {
  std::unordered_map<std::string, xml_node*> by_id;
  std::unordered_map<std::string, xml_node*> by_uid;

  [[nodiscard]] xml_node* resolve(const xml_node* ref_node) const {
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

// Maps known Premiere Lumetri Color numeric parameters on a clip's effects
// into a valid qcore-color JSON preset attached to clip.color_preset_json.
void build_color_preset_from_clip_effects(clip_item& clip) {
  using qcore::json::value;
  if (!clip.color_preset_json.empty()) {
    return;
  }

  value::object_type exp_params;
  value::object_type con_params;
  value::object_type tr_params;
  value::object_type wb_params;
  value::object_type ci_params;
  value::object_type vig_params;
  value::object_type shp_params;

  auto clamp_d = [](double v, double lo, double hi) {
    return std::max(lo, std::min(hi, v));
  };

  for (const effect_ref& eff : clip.effects) {
    if (!eff.enabled) {
      continue;
    }
    for (const effect_param_ref& ep : eff.numeric_params) {
      if (ep.name == "Exposure") {
        exp_params.emplace_back("stops",
                                value::number(clamp_d(ep.value, -5.0, 5.0)));
      } else if (ep.name == "Contrast") {
        con_params.emplace_back("amount",
                                value::number(clamp_d(ep.value, -100.0, 100.0)));
      } else if (ep.name == "Highlights") {
        tr_params.emplace_back("highlights",
                               value::number(clamp_d(ep.value, -100.0, 100.0)));
      } else if (ep.name == "Shadows") {
        tr_params.emplace_back("shadows",
                               value::number(clamp_d(ep.value, -100.0, 100.0)));
      } else if (ep.name == "Whites") {
        tr_params.emplace_back("whites",
                               value::number(clamp_d(ep.value, -100.0, 100.0)));
      } else if (ep.name == "Blacks") {
        tr_params.emplace_back("blacks",
                               value::number(clamp_d(ep.value, -100.0, 100.0)));
      } else if (ep.name == "Temperature") {
        wb_params.emplace_back("temperature",
                               value::number(clamp_d(ep.value, -100.0, 100.0)));
      } else if (ep.name == "Tint") {
        wb_params.emplace_back("tint",
                               value::number(clamp_d(ep.value, -100.0, 100.0)));
      } else if (ep.name == "Saturation") {
        ci_params.emplace_back("saturation",
                               value::number(clamp_d(ep.value, 0.0, 200.0)));
      } else if (ep.name == "Vibrance") {
        ci_params.emplace_back("vibrance",
                               value::number(clamp_d(ep.value, -100.0, 100.0)));
      } else if (ep.name == "Vignette Amount") {
        vig_params.emplace_back("amount",
                                value::number(clamp_d(ep.value, -5.0, 5.0)));
      } else if (ep.name == "Sharpen") {
        shp_params.emplace_back("amount",
                                value::number(clamp_d(ep.value, 0.0, 100.0)));
      }
    }
  }

  value::array_type effects_arr;
  auto push_fx = [&](const char* id, value::object_type& params) {
    if (params.empty()) {
      return;
    }
    value::object_type fx;
    fx.emplace_back("id", value::string(id));
    fx.emplace_back("enabled", value::boolean(true));
    fx.emplace_back("params", value::object(std::move(params)));
    effects_arr.push_back(value::object(std::move(fx)));
  };

  push_fx("exposure", exp_params);
  push_fx("contrast", con_params);
  push_fx("tone_range", tr_params);
  push_fx("white_balance", wb_params);
  push_fx("colour_intensity", ci_params);
  push_fx("vignette", vig_params);
  push_fx("sharpen", shp_params);

  if (effects_arr.empty()) {
    return;
  }

  value::object_type out_desc;
  out_desc.emplace_back("format", value::string("png16"));
  out_desc.emplace_back("working_space", value::string("rec709"));
  out_desc.emplace_back("jpeg_quality", value::unsigned_integer(95));

  value::object_type preset_obj;
  preset_obj.emplace_back("schema_version", value::unsigned_integer(1));
  preset_obj.emplace_back("id", value::string("prproj_" + clip.id));
  preset_obj.emplace_back("name", value::string("Premiere Lumetri (" + clip.name + ")"));
  preset_obj.emplace_back("family", value::string("imported_prproj"));
  preset_obj.emplace_back("rationale",
                          value::string("Mapped from Premiere Lumetri Color parameters"));
  preset_obj.emplace_back("working_space", value::string("rec709"));
  preset_obj.emplace_back("effects", value::array(std::move(effects_arr)));
  preset_obj.emplace_back("output", value::object(std::move(out_desc)));
  clip.color_preset_json = value::object(std::move(preset_obj)).to_string();
}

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
              // Premiere's own parameter id travels with the value. A writer
              // that matched on the display name alone would write one
              // parameter's value into a sibling that happens to share the
              // name; the id is what tells them apart.
              std::string parameter_id;
              if (const std::string* pid = p_obj->attr("ParameterID");
                  pid != nullptr) {
                parameter_id = *pid;
              } else {
                parameter_id = p_obj->child_text("ParameterID");
              }
              eff.numeric_params.push_back(effect_param_ref{
                  .name = pname, .value = val, .parameter_id = parameter_id});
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
  build_color_preset_from_clip_effects(clip);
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

// Splices model-owned values into the preserved source instead of
// re-serialising the document.
//
// Why not serialise the DOM: a DOM cannot reproduce the source's indentation,
// its choice of self-closing versus paired empty elements, or the spelling of
// its character entities. Any of those differences makes a save that changed
// nothing produce a different file, which the owner's decision 1 forbids. So
// the preserved source is the document, every element the model can change
// carries the byte span of its text, and a save is a list of replacements
// against those spans. Everything else - unknown classes, base64 payloads,
// UI state, keyframe lists, off-timeline clips - is returned untouched because
// nobody writes it.

[[nodiscard]] std::string trim_spaces(std::string_view sv) {
  std::size_t begin = 0;
  std::size_t end = sv.size();
  auto is_space = [](char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
  };
  while (begin < end && is_space(sv[begin])) {
    ++begin;
  }
  while (end > begin && is_space(sv[end - 1])) {
    --end;
  }
  return std::string(sv.substr(begin, end - begin));
}

[[nodiscard]] std::string format_real(double value) {
  char buffer[64];
  const auto res = std::to_chars(buffer, buffer + sizeof(buffer), value);
  if (res.ec != std::errc()) {
    return std::string{};
  }
  return std::string(buffer, res.ptr);
}

// True when the text already states exactly this number, in any spelling.
// "100." and "100" are the same value and a save must not rewrite either.
[[nodiscard]] bool text_states_number(std::string_view text, double value) {
  const std::string trimmed = trim_spaces(text);
  if (trimmed.empty()) {
    return false;
  }
  char* end = nullptr;
  const double stated = std::strtod(trimmed.c_str(), &end);
  if (end == trimmed.c_str()) {
    return false;
  }
  while (end != nullptr && *end != '\0') {
    if (*end != ' ' && *end != '\t' && *end != '\r' && *end != '\n') {
      return false;
    }
    ++end;
  }
  return stated == value;
}

[[nodiscard]] std::string parameter_id_of(const xml_node& param) {
  if (const std::string* id = param.attr("ParameterID"); id != nullptr) {
    return trim_spaces(*id);
  }
  return trim_spaces(param.child_text("ParameterID"));
}

[[nodiscard]] xml_node* find_element_by_object_id(xml_node& node,
                                                  std::string_view id) {
  if (const std::string* oid = node.attr("ObjectID");
      oid != nullptr && *oid == id) {
    return &node;
  }
  if (const std::string* uid = node.attr("ObjectUID");
      uid != nullptr && *uid == id) {
    return &node;
  }
  for (xml_node& child : node.children) {
    if (xml_node* hit = find_element_by_object_id(child, id);
        hit != nullptr) {
      return hit;
    }
  }
  return nullptr;
}

struct preserved_edit_context {
  std::vector<xml_edit>* edits = nullptr;
  import_report* report = nullptr;
  std::vector<std::pair<std::size_t, std::size_t>> removed;

  [[nodiscard]] bool inside_removed(std::size_t offset) const noexcept {
    for (const auto& [begin, end] : removed) {
      if (offset >= begin && offset < end) {
        return true;
      }
    }
    return false;
  }

  // One text replacement. A named-field request rather than a parameter list,
  // because the value and the location are both strings and a call site that
  // passed them in the wrong order would still compile. That is the same shape
  // as the defect this writer exists to remove - a parameter identified by its
  // position instead of by its name - so it does not get to live here.
  struct text_edit {
    const xml_node* node = nullptr;
    std::string_view value;
    std::string_view location;
  };

  // Replaces one element's text with the request's value, or records why it
  // could not.
  void set_text(const text_edit& edit) {
    const xml_node& node = *edit.node;
    if (!node.from_source) {
      report->record_dropped(import_finding{
          .kind = "prproj_writer_no_span",
          .location = std::string(edit.location),
          .detail = "element was not parsed from the preserved source, so its "
                    "text cannot be spliced",
      });
      return;
    }
    if (inside_removed(node.text_begin)) {
      return;
    }
    if (std::string_view{node.text} == edit.value) {
      return;
    }
    edits->push_back(xml_edit{.offset = node.text_begin,
                              .length = node.text_end - node.text_begin,
                              .text = escape_xml(edit.value)});
  }

  // One child-element text replacement, for the same reason set_text takes a
  // request: three strings in a row are three strings a caller can swap.
  struct child_edit {
    const xml_node* parent = nullptr;
    std::string_view tag;
    std::string_view value;
    std::string_view location;
  };

  void set_child(const child_edit& edit) {
    const xml_node& parent = *edit.parent;
    const xml_node* child = parent.find_child(edit.tag);
    const std::string location =
        std::string(edit.location) + "/" + std::string(edit.tag);
    if (child == nullptr) {
      report->record_dropped(import_finding{
          .kind = "prproj_writer_missing_element",
          .location = location,
          .detail = "the file states no <" + std::string(edit.tag) +
                    "> here; this writer changes stated values and does not "
                    "insert elements",
      });
      return;
    }
    set_text({.node = child, .value = edit.value, .location = location});
  }
};

void collect_preserved_prproj_edits(xml_node& root,
                                    const timeline_project& project,
                                    preserved_edit_context& ctx) {
  mutable_object_index index;
  index.by_id.reserve(root.children.size());
  index.by_uid.reserve(root.children.size());
  for (xml_node& child : root.children) {
    if (const std::string* oid = child.attr("ObjectID"); oid != nullptr) {
      index.by_id[*oid] = &child;
    }
    if (const std::string* ouid = child.attr("ObjectUID"); ouid != nullptr) {
      index.by_uid[*ouid] = &child;
    }
  }

  auto lookup = [&](const std::string& id) -> xml_node* {
    if (const auto it = index.by_uid.find(id); it != index.by_uid.end()) {
      return it->second;
    }
    if (const auto it = index.by_id.find(id); it != index.by_id.end()) {
      return it->second;
    }
    return nullptr;
  };

  // Deletion (owner decision 7). The element's whole span goes; references to
  // it are the caller's business, because only the document layer knows
  // whether a reference was meant to go too.
  for (const std::string& id : project.removed_object_ids) {
    xml_node* node = lookup(id);
    if (node == nullptr) {
      node = find_element_by_object_id(root, id);
    }
    if (node == nullptr) {
      ctx.report->record_dropped(import_finding{
          .kind = "prproj_remove_unknown_object",
          .location = "PremiereData",
          .detail = "removal named object '" + id +
                    "', which this document does not state",
      });
      continue;
    }
    ctx.removed.emplace_back(node->begin, node->end);
    ctx.edits->push_back(xml_edit{.offset = node->begin,
                                  .length = node->end - node->begin,
                                  .text = std::string{}});
  }

  // Media titles and paths.
  for (const media_ref& m : project.media) {
    xml_node* m_node = lookup(m.id);
    if (m_node == nullptr || m_node->tag != "Media") {
      continue;
    }
    const std::string location = "Media/" + m.id;
    if (!m.name.empty()) {
      ctx.set_child({.parent = m_node, .tag = "Title", .value = m.name, .location = location});
    }
    if (!m.path.empty()) {
      ctx.set_child({.parent = m_node,
                     .tag = "ActualMediaFilePath",
                     .value = m.path,
                     .location = location});
      ctx.set_child({.parent = m_node,
                     .tag = "FilePath",
                     .value = m.path,
                     .location = location});
    }
  }

  // Sequences, track items, subclips and effect values.
  for (const sequence& seq : project.sequences) {
    if (xml_node* seq_node = lookup(seq.id);
        seq_node != nullptr && seq_node->tag == "Sequence") {
      ctx.set_child({.parent = seq_node,
                     .tag = "Name",
                     .value = seq.name,
                     .location = std::string("Sequence/") + seq.id});
    }

    for (const track& trk : seq.tracks) {
      for (const clip_item& clip : trk.clips) {
        xml_node* item_node = lookup(clip.id);
        if (item_node == nullptr) {
          continue;
        }
        xml_node* cti = item_node->find_child_mut("ClipTrackItem");
        if (cti == nullptr) {
          continue;
        }
        const std::string item_location = "ClipTrackItem/" + clip.id;
        if (xml_node* ti = cti->find_child_mut("TrackItem"); ti != nullptr) {
          ctx.set_child({.parent = ti,
                         .tag = "Start",
                         .value = std::to_string(clip.start_ticks),
                         .location = item_location});
          ctx.set_child({.parent = ti,
                         .tag = "End",
                         .value = std::to_string(clip.end_ticks),
                         .location = item_location});
        }
        if (xml_node* subclip_node = index.resolve(cti->find_child("SubClip"));
            subclip_node != nullptr) {
          if (!clip.name.empty()) {
            ctx.set_child({.parent = subclip_node,
                           .tag = "Name",
                           .value = clip.name,
                           .location = std::string("SubClip/") + clip.id});
          }
          if (xml_node* clip_node =
                  index.resolve(subclip_node->find_child("Clip"));
              clip_node != nullptr) {
            if (xml_node* base_clip = clip_node->find_child_mut("Clip");
                base_clip != nullptr) {
              ctx.set_child({.parent = base_clip,
                             .tag = "InPoint",
                             .value = std::to_string(clip.in_ticks),
                             .location = item_location});
              ctx.set_child({.parent = base_clip,
                             .tag = "OutPoint",
                             .value = std::to_string(clip.out_ticks),
                             .location = item_location});
            }
          }
        }

        for (const effect_ref& eff : clip.effects) {
          xml_node* comp_obj = lookup(eff.id);
          if (comp_obj == nullptr) {
            continue;
          }
          xml_node* comp_base = comp_obj->find_child_mut("Component");
          if (comp_base == nullptr) {
            continue;
          }
          const std::string comp_location = "Component/" + eff.id;
          ctx.set_child({.parent = comp_base,
                         .tag = "Bypass",
                         .value = eff.enabled ? "false" : "true",
                         .location = comp_location});
          xml_node* params = comp_base->find_child_mut("Params");
          if (params == nullptr) {
            continue;
          }
          for (const xml_node& p_entry : params->children) {
            xml_node* p_obj = index.resolve(&p_entry);
            if (p_obj == nullptr) {
              continue;
            }
            const std::string param_id = parameter_id_of(*p_obj);
            std::string p_location = comp_location;
            p_location.append("/Param[").append(param_id).append("]");
            if (param_id.empty()) {
              // Owner decision 5: never fall back to the display name. A
              // parameter the file does not identify is left alone.
              ctx.report->record_dropped(import_finding{
                  .kind = "prproj_param_without_id",
                  .location = p_location,
                  .detail = "parameter states no ParameterID; the writer will "
                            "not address it by name",
              });
              continue;
            }
            const effect_param_ref* wanted = nullptr;
            for (const effect_param_ref& ep : eff.numeric_params) {
              if (ep.parameter_id == param_id) {
                wanted = &ep;
                break;
              }
            }
            if (wanted == nullptr) {
              continue;
            }
            const xml_node* keyframes = p_obj->find_child("Keyframes");
            if (keyframes != nullptr && !trim_spaces(keyframes->text).empty()) {
              // Writing a value beside keyframes the model does not own
              // produces a document that contradicts itself. Refuse, and say
              // so, until the model carries the track.
              ctx.report->record_dropped(import_finding{
                  .kind = "prproj_keyframes_not_modelled",
                  .location = p_location + "/Keyframes",
                  .detail = "parameter states a keyframe list this model does "
                            "not own; its value was not written",
              });
              continue;
            }
            const xml_node* current = p_obj->find_child("CurrentValue");
            if (current == nullptr) {
              ctx.report->record_dropped(import_finding{
                  .kind = "prproj_param_value_not_written",
                  .location = p_location,
                  .detail = "parameter states no CurrentValue and this writer "
                            "does not insert elements",
              });
              continue;
            }
            if (text_states_number(current->text, wanted->value)) {
              continue;
            }
            const std::string formatted = format_real(wanted->value);
            if (formatted.empty()) {
              ctx.report->record_dropped(import_finding{
                  .kind = "prproj_param_value_not_written",
                  .location = p_location,
                  .detail = "value could not be formatted as a number",
              });
              continue;
            }
            ctx.set_text({.node = current,
                          .value = formatted,
                          .location = p_location + "/CurrentValue"});
          }
        }
      }
    }
  }
}

// Builds a fresh, self-consistent <PremiereData Version="3"> XML string from a
// timeline_project that was not originally loaded from .prproj.
[[nodiscard]] std::string build_fresh_prproj_xml(
    const timeline_project& project) {
  std::ostringstream out;
  out << "<?xml version=\"1.0\" encoding=\"UTF-8\" ?>\n";
  out << "<PremiereData Version=\"3\">\n";

  std::size_t next_id = 10;
  auto alloc_id = [&]() -> std::string { return std::to_string(next_id++); };

  // Emit Media objects
  std::unordered_map<std::string, std::string> media_uid_map;
  for (std::size_t mi = 0; mi < project.media.size(); ++mi) {
    const media_ref& m = project.media[mi];
    const std::string uid = m.id.empty() ? ("media-" + std::to_string(mi + 1)) : m.id;
    media_uid_map[m.id] = uid;
    out << "  <Media ObjectUID=\"" << escape_xml(uid) << "\" Version=\"27\">\n";
    out << "    <Title>" << escape_xml(m.name) << "</Title>\n";
    out << "    <FilePath>" << escape_xml(m.path) << "</FilePath>\n";
    out << "    <ActualMediaFilePath>" << escape_xml(m.path)
        << "</ActualMediaFilePath>\n";
    out << "  </Media>\n";
  }

  for (std::size_t si = 0; si < project.sequences.size(); ++si) {
    const sequence& seq = project.sequences[si];
    const std::string seq_uid =
        seq.id.empty() ? ("seq-" + std::to_string(si + 1)) : seq.id;
    const std::string vtg_id = alloc_id();
    const std::string atg_id = alloc_id();

    std::vector<std::string> video_track_uids;
    std::vector<std::string> audio_track_uids;
    std::ostringstream track_objects;
    std::ostringstream item_objects;

    for (std::size_t ti = 0; ti < seq.tracks.size(); ++ti) {
      const track& trk = seq.tracks[ti];
      const bool is_audio = (trk.kind == track_kind::audio);
      const std::string trk_uid =
          (is_audio ? "atrk-" : "vtrk-") + std::to_string(si + 1) + "-" +
          std::to_string(ti + 1);
      if (is_audio) {
        audio_track_uids.push_back(trk_uid);
      } else {
        video_track_uids.push_back(trk_uid);
      }

      std::vector<std::string> item_ids;
      for (const clip_item& clip : trk.clips) {
        const std::string item_id = alloc_id();
        const std::string subclip_id = alloc_id();
        const std::string clip_obj_id = alloc_id();
        const std::string source_id = alloc_id();
        item_ids.push_back(item_id);

        // Optional ComponentChain for numeric effects
        std::string chain_id;
        if (!clip.effects.empty()) {
          chain_id = alloc_id();
          std::vector<std::string> comp_ids;
          for (const effect_ref& eff : clip.effects) {
            const std::string comp_id = alloc_id();
            comp_ids.push_back(comp_id);
            std::vector<std::string> param_ids;
            for (const effect_param_ref& ep : eff.numeric_params) {
              const std::string pid = alloc_id();
              param_ids.push_back(pid);
              item_objects
                  << "  <"
                  << (is_audio ? "AudioComponentParam" : "VideoComponentParam")
                  << " ObjectID=\"" << pid << "\" Version=\"9\">\n"
                  << "    <Name>" << escape_xml(ep.name) << "</Name>\n"
                  << "    <CurrentValue>" << ep.value << "</CurrentValue>\n"
                  << "  </"
                  << (is_audio ? "AudioComponentParam" : "VideoComponentParam")
                  << ">\n";
            }
            item_objects
                << "  <"
                << (is_audio ? "AudioFilterComponent" : "VideoFilterComponent")
                << " ObjectID=\"" << comp_id << "\" Version=\"3\">\n"
                << "    <Component Version=\"6\">\n"
                << "      <DisplayName>" << escape_xml(eff.name)
                << "</DisplayName>\n"
                << "      <Bypass>" << (eff.enabled ? "false" : "true")
                << "</Bypass>\n"
                << "      <Params Version=\"1\">\n";
            for (std::size_t pi = 0; pi < param_ids.size(); ++pi) {
              item_objects << "        <Param Index=\"" << pi
                           << "\" ObjectRef=\"" << param_ids[pi] << "\"/>\n";
            }
            item_objects
                << "      </Params>\n"
                << "    </Component>\n"
                << "  </"
                << (is_audio ? "AudioFilterComponent" : "VideoFilterComponent")
                << ">\n";
          }
          item_objects
              << "  <"
              << (is_audio ? "AudioComponentChain" : "VideoComponentChain")
              << " ObjectID=\"" << chain_id << "\" Version=\"2\">\n"
              << "    <ComponentChain Version=\"2\">\n"
              << "      <Components Version=\"1\">\n";
          for (std::size_t ci = 0; ci < comp_ids.size(); ++ci) {
            item_objects << "        <Component Index=\"" << ci
                         << "\" ObjectRef=\"" << comp_ids[ci] << "\"/>\n";
          }
          item_objects
              << "      </Components>\n"
              << "    </ComponentChain>\n"
              << "  </"
              << (is_audio ? "AudioComponentChain" : "VideoComponentChain")
              << ">\n";
        }

        const auto mit = media_uid_map.find(clip.media_id);
        const std::string resolved_media =
            (mit != media_uid_map.end()) ? mit->second : clip.media_id;

        item_objects
            << "  <" << (is_audio ? "AudioMediaSource" : "VideoMediaSource")
            << " ObjectID=\"" << source_id << "\" Version=\"2\">\n"
            << "    <MediaSource Version=\"3\">\n"
            << "      <Media ObjectURef=\"" << escape_xml(resolved_media)
            << "\"/>\n"
            << "    </MediaSource>\n"
            << "  </" << (is_audio ? "AudioMediaSource" : "VideoMediaSource")
            << ">\n";

        item_objects
            << "  <" << (is_audio ? "AudioClip" : "VideoClip")
            << " ObjectID=\"" << clip_obj_id << "\" Version=\"6\">\n"
            << "    <Clip Version=\"18\">\n"
            << "      <InPoint>" << clip.in_ticks << "</InPoint>\n"
            << "      <OutPoint>" << clip.out_ticks << "</OutPoint>\n"
            << "      <Source ObjectRef=\"" << source_id << "\"/>\n"
            << "    </Clip>\n"
            << "  </" << (is_audio ? "AudioClip" : "VideoClip") << ">\n";

        item_objects
            << "  <SubClip ObjectID=\"" << subclip_id << "\" Version=\"4\">\n"
            << "    <Name>" << escape_xml(clip.name) << "</Name>\n"
            << "    <Clip ObjectRef=\"" << clip_obj_id << "\"/>\n"
            << "  </SubClip>\n";

        item_objects
            << "  <" << (is_audio ? "AudioClipTrackItem" : "VideoClipTrackItem")
            << " ObjectID=\"" << item_id << "\" Version=\"6\">\n"
            << "    <ClipTrackItem Version=\"8\">\n";
        if (!chain_id.empty()) {
          item_objects << "      <ComponentOwner Version=\"1\">\n"
                       << "        <Components ObjectRef=\"" << chain_id
                       << "\"/>\n"
                       << "      </ComponentOwner>\n";
        }
        item_objects
            << "      <TrackItem Version=\"3\">\n"
            << "        <Start>" << clip.start_ticks << "</Start>\n"
            << "        <End>" << clip.end_ticks << "</End>\n"
            << "      </TrackItem>\n"
            << "      <SubClip ObjectRef=\"" << subclip_id << "\"/>\n"
            << "    </ClipTrackItem>\n"
            << "  </" << (is_audio ? "AudioClipTrackItem" : "VideoClipTrackItem")
            << ">\n";
      }

      track_objects
          << "  <" << (is_audio ? "AudioClipTrack" : "VideoClipTrack")
          << " ObjectUID=\"" << escape_xml(trk_uid) << "\" Version=\"1\">\n"
          << "    <ClipTrack Version=\"2\">\n"
          << "      <ClipItems Version=\"3\">\n"
          << "        <TrackItems Version=\"1\">\n";
      for (std::size_t ii = 0; ii < item_ids.size(); ++ii) {
        track_objects << "          <TrackItem Index=\"" << ii
                      << "\" ObjectRef=\"" << item_ids[ii] << "\"/>\n";
      }
      track_objects
          << "        </TrackItems>\n"
          << "      </ClipItems>\n"
          << "    </ClipTrack>\n"
          << "  </" << (is_audio ? "AudioClipTrack" : "VideoClipTrack")
          << ">\n";
    }

    // VideoTrackGroup
    out << "  <VideoTrackGroup ObjectID=\"" << vtg_id << "\" Version=\"12\">\n"
        << "    <TrackGroup Version=\"1\">\n"
        << "      <Tracks Version=\"1\">\n";
    for (std::size_t vi = 0; vi < video_track_uids.size(); ++vi) {
      out << "        <Track Index=\"" << vi << "\" ObjectURef=\""
          << escape_xml(video_track_uids[vi]) << "\"/>\n";
    }
    out << "      </Tracks>\n"
        << "      <FrameRate>" << frame_duration_ticks_from_fps(seq.fps)
        << "</FrameRate>\n"
        << "    </TrackGroup>\n"
        << "  </VideoTrackGroup>\n";

    // AudioTrackGroup
    out << "  <AudioTrackGroup ObjectID=\"" << atg_id << "\" Version=\"6\">\n"
        << "    <TrackGroup Version=\"1\">\n"
        << "      <Tracks Version=\"1\">\n";
    for (std::size_t ai = 0; ai < audio_track_uids.size(); ++ai) {
      out << "        <Track Index=\"" << ai << "\" ObjectURef=\""
          << escape_xml(audio_track_uids[ai]) << "\"/>\n";
    }
    out << "      </Tracks>\n"
        << "      <FrameRate>5292000</FrameRate>\n"
        << "    </TrackGroup>\n"
        << "  </AudioTrackGroup>\n";

    out << track_objects.str();
    out << item_objects.str();

    // Sequence
    out << "  <Sequence ObjectUID=\"" << escape_xml(seq_uid)
        << "\" Version=\"11\">\n"
        << "    <Name>" << escape_xml(seq.name) << "</Name>\n"
        << "    <TrackGroups Version=\"1\">\n"
        << "      <TrackGroup Version=\"1\" Index=\"0\"><Second ObjectRef=\""
        << vtg_id << "\"/></TrackGroup>\n"
        << "      <TrackGroup Version=\"1\" Index=\"1\"><Second ObjectRef=\""
        << atg_id << "\"/></TrackGroup>\n"
        << "    </TrackGroups>\n"
        << "  </Sequence>\n";
  }

  out << "</PremiereData>\n";
  return out.str();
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
    return qcore::result<timeline_project>::err(make_error(
        errors::kMalformedXml,
        "prproj: expected root <PremiereData>, got <" + root.tag + ">"));
  }

  const std::string* ver_attr = root.attr("Version");
  if (ver_attr == nullptr || ver_attr->empty()) {
    return qcore::result<timeline_project>::err(make_error(
        errors::kMissingField,
        "prproj: <PremiereData> missing Version attribute"));
  }
  std::int64_t ver_num = 0;
  if (!parse_i64(*ver_attr, ver_num) ||
      ver_num < static_cast<std::int64_t>(kMinSupportedPrprojVersion)) {
    // The floor, not a ceiling: below version 1 the element graph this reader
    // walks does not exist, so there is nothing to parse rather than
    // something unknown.
    return qcore::result<timeline_project>::err(make_error(
        errors::kUnsupportedVersion,
        "prproj: PremiereData Version '" + *ver_attr +
            "' is below the oldest version this reader understands (" +
            std::to_string(kMinSupportedPrprojVersion) + ")"));
  }

  timeline_project project;
  project.source_format = "prproj";
  project.source_version = *ver_attr;
  project.preserved_prproj_xml = xml_str.value();
  project.preserved_prproj_gzip.assign(gzip_bytes.begin(), gzip_bytes.end());
  project.report.record_understood();
  if (static_cast<std::uint32_t>(ver_num) > kMaxSupportedPrprojVersion) {
    // Owner decision 4: parse what is known and record the rest, never refuse.
    // Everything this reader does not recognise is still carried by the
    // preserved source, so a newer file opens, edits and saves.
    project.report.record_dropped(import_finding{
        .kind = "prproj_newer_version",
        .location = "PremiereData",
        .detail = "PremiereData Version " + *ver_attr +
                  " is newer than the version this reader was written against (" +
                  std::to_string(kMaxSupportedPrprojVersion) +
                  "); known elements were parsed and everything else is "
                  "carried unchanged in the preserved source",
    });
  }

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

    for (const xml_node& sub : child.children) {
      if (const std::string* enc = sub.attr("Encoding");
          enc != nullptr && *enc == "base64") {
        project.report.record_dropped(import_finding{
            .kind = "prproj_opaque_blob",
            .location = child.tag + "/" + sub.tag,
            .detail = "opaque base64 Premiere blob preserved verbatim",
        });
      }
    }
  }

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
    // What the file itself states about availability. The names below are the
    // ones a project uses to mark an item offline, or to point at a proxy or a
    // render file; a project that states none of them leaves all three false
    // and the availability pass answers from the path alone.
    auto states_true = [&](std::string_view tag) {
      const std::string text = child.child_text(tag);
      return text == "true" || text == "1";
    };
    m.offline_stated = states_true("Offline") || states_true("IsOffline") ||
                       states_true("MediaOffline");
    m.proxy_stated = !child.child_text("ProxyPath").empty() ||
                     !child.child_text("ProxyFilePath").empty() ||
                     states_true("ProxyMedia");
    m.render_stated = !child.child_text("RenderFilePath").empty() ||
                      states_true("RenderFile");
    project.media.push_back(std::move(m));
    project.report.record_understood();
  }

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

qcore::result<std::vector<std::uint8_t>> write_prproj(
    const timeline_project& project) {
  import_report discarded;
  return write_prproj(project, discarded);
}

qcore::result<std::vector<std::uint8_t>> write_prproj(
    const timeline_project& project, import_report& report) {
  std::string xml_payload;
  if (!project.preserved_prproj_xml.empty()) {
    auto parsed = parse_xml(project.preserved_prproj_xml);
    if (!parsed.has_value()) {
      return qcore::result<std::vector<std::uint8_t>>::err(parsed.error());
    }
    xml_node root = std::move(parsed).take_value();
    std::vector<xml_edit> edits;
    preserved_edit_context ctx;
    ctx.edits = &edits;
    ctx.report = &report;
    collect_preserved_prproj_edits(root, project, ctx);
    auto spliced =
        apply_xml_edits(project.preserved_prproj_xml, std::move(edits));
    if (!spliced.has_value()) {
      return qcore::result<std::vector<std::uint8_t>>::err(spliced.error());
    }
    xml_payload = std::move(spliced).take_value();
    // A save that changed nothing returns the file exactly as it arrived,
    // gzip container included, so "open and save without edits" is byte
    // identity rather than byte identity after decompression.
    if (xml_payload == project.preserved_prproj_xml &&
        !project.preserved_prproj_gzip.empty()) {
      return qcore::result<std::vector<std::uint8_t>>::ok(
          project.preserved_prproj_gzip);
    }
  } else {
    if (project.sequences.empty()) {
      return qcore::result<std::vector<std::uint8_t>>::err(make_error(
          errors::kMissingField,
          "prproj: cannot write fresh .prproj with zero sequences"));
    }
    xml_payload = build_fresh_prproj_xml(project);
  }

  return gzip_compress(xml_payload);
}

// ---------------------------------------------------------------------------
// ORDER 65 §4.4 item 3 (Stage E): the reader produces qcore-project objects.
// ---------------------------------------------------------------------------

namespace {

[[nodiscard]] bool parse_u32(std::string_view sv, std::uint32_t& out) noexcept {
  const auto* first = sv.data();
  const auto* last = sv.data() + sv.size();
  if (first == last) {
    return false;
  }
  std::uint32_t value = 0;
  const auto res = std::from_chars(first, last, value);
  if (res.ec != std::errc() || res.ptr != last) {
    return false;
  }
  out = value;
  return true;
}

[[nodiscard]] bool parse_double(std::string_view sv, double& out) noexcept {
  const auto* first = sv.data();
  const auto* last = sv.data() + sv.size();
  if (first == last) {
    return false;
  }
  double value = 0.0;
  const auto res = std::from_chars(first, last, value);
  if (res.ec != std::errc() || res.ptr != last) {
    return false;
  }
  out = value;
  return true;
}

[[nodiscard]] std::string trim_ascii(std::string_view sv) {
  std::size_t begin = 0;
  std::size_t end = sv.size();
  auto is_space = [](char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
  };
  while (begin < end && is_space(sv[begin])) {
    ++begin;
  }
  while (end > begin && is_space(sv[end - 1])) {
    --end;
  }
  return std::string(sv.substr(begin, end - begin));
}

// The standard base64 alphabet, no URL variant. Whitespace is skipped; data
// after padding is refused; any other character is refused. A payload this
// does not decode is reported as dropped rather than stored half-decoded.
[[nodiscard]] bool decode_base64(std::string_view text,
                                 std::vector<std::uint8_t>& out) {
  out.clear();
  std::uint32_t accumulator = 0;
  int bits = 0;
  bool saw_padding = false;
  for (const char c : text) {
    if (c == '\n' || c == '\r' || c == ' ' || c == '\t') {
      continue;
    }
    if (c == '=') {
      saw_padding = true;
      continue;
    }
    if (saw_padding) {
      return false;
    }
    int value = -1;
    if (c >= 'A' && c <= 'Z') {
      value = c - 'A';
    } else if (c >= 'a' && c <= 'z') {
      value = c - 'a' + 26;
    } else if (c >= '0' && c <= '9') {
      value = c - '0' + 52;
    } else if (c == '+') {
      value = 62;
    } else if (c == '/') {
      value = 63;
    } else {
      return false;
    }
    accumulator = (accumulator << 6U) | static_cast<std::uint32_t>(value);
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out.push_back(
          static_cast<std::uint8_t>((accumulator >> bits) & 0xFFU));
    }
  }
  return true;
}

// The value a parameter element states. A file may leave a parameter without a
// value, which is `none` and not zero (qcore::project::property_value).
[[nodiscard]] project::property_value read_parameter_value(
    const xml_node& param, bool& decoded_ok) {
  decoded_ok = true;
  const xml_node* value_node = param.find_child("StartKeyframeValue");
  if (value_node == nullptr) {
    value_node = param.find_child("CurrentValue");
  }
  if (value_node == nullptr) {
    value_node = param.find_child("Value");
  }
  if (value_node == nullptr) {
    return project::property_value{};
  }

  const std::string* encoding = value_node->attr("Encoding");
  if (encoding != nullptr && *encoding == "base64") {
    project::blob_value blob;
    if (!decode_base64(value_node->text, blob.bytes)) {
      decoded_ok = false;
      return project::property_value{};
    }
    if (const std::string* hash = value_node->attr("BinaryHash");
        hash != nullptr) {
      blob.hash = *hash;
    }
    return project::property_value::blob(std::move(blob));
  }

  const std::string text = trim_ascii(value_node->text);
  if (text.empty()) {
    return project::property_value{};
  }
  if (text == "true" || text == "false") {
    return project::property_value::boolean(text == "true");
  }
  std::int64_t integer = 0;
  if (text.find('.') == std::string::npos && parse_i64(text, integer)) {
    return project::property_value::integer(integer);
  }
  double real = 0.0;
  if (parse_double(text, real)) {
    return project::property_value::real(real);
  }
  return project::property_value::text(text);
}

[[nodiscard]] bool attr_is_true(const xml_node& node,
                                std::string_view name) noexcept {
  const std::string* value = node.attr(name);
  return value != nullptr && (*value == "true" || *value == "1");
}

// A parameter element states its own stable id in ParameterID, which is the
// property's identity (ORDER 65 §4.3). A file states that id in two forms:
// as an attribute on the parameter element, and as a <ParameterID> child
// element. Both forms are read, so a real .prproj file and a document that
// states the attribute form produce the same properties. An element that
// states a control type but no id in either form cannot be keyed, so it is
// reported rather than given an invented id: a made-up id would collide with
// a real one in the same set.
//
// The position a file writes when a property is not animated: -100 hours in
// ticks. It is a position, not a keyframe, and a reader that kept it would
// turn every parameter in the file into a time-varying one.
//
// Time-varying rule (ORDER 65 item 4): a property is time-varying when the
// file marks IsTimeVarying true (attribute or child element), or when its
// StartKeyframe record or StartKeyframePosition states a position other
// than the sentinel above. A StartKeyframe whose position is the sentinel
// means not animated, however the record's value field reads.
inline constexpr std::int64_t kNoKeyframePosition = -91445760000000000LL;

// The ParameterID a parameter element states, in either form, or an empty
// string when it states none.
[[nodiscard]] std::string parameter_id_text(const xml_node& param) {
  if (const std::string* id = param.attr("ParameterID"); id != nullptr) {
    return *id;
  }
  return trim_ascii(param.child_text("ParameterID"));
}

// The first-keyframe position a parameter states, from its StartKeyframe
// record (position ticks first, then the value) or its StartKeyframePosition
// element. False when the parameter states neither in a parseable form.
[[nodiscard]] bool start_keyframe_position(const xml_node& param,
                                           std::int64_t& ticks) {
  const std::string start = trim_ascii(param.child_text("StartKeyframe"));
  if (!start.empty()) {
    const std::size_t comma = start.find(',');
    if (comma != std::string::npos &&
        parse_i64(trim_ascii(std::string_view(start).substr(0, comma)),
                  ticks)) {
      return true;
    }
  }
  const std::string position =
      trim_ascii(param.child_text("StartKeyframePosition"));
  return !position.empty() && parse_i64(position, ticks);
}

[[nodiscard]] bool parameter_is_time_varying(const xml_node& param) {
  if (attr_is_true(param, "IsTimeVarying") ||
      trim_ascii(param.child_text("IsTimeVarying")) == "true") {
    return true;
  }
  std::int64_t ticks = 0;
  return start_keyframe_position(param, ticks) &&
         ticks != kNoKeyframePosition;
}

// Builds one property on `target` from a parameter element whose identity
// has already been settled. A duplicate id, an undecodable value or a bad
// id is reported in `report` and the property is not kept.
void add_property(const xml_node& param, std::uint32_t id,
                  const std::string& location, project::object& target,
                  import_report& report,
                  std::vector<prproj_keyframe_track>& tracks) {
  project::property_def definition;
  definition.id = project::property_id{id};
  if (const std::string* control = param.attr("ParameterControlType");
      control != nullptr) {
    std::uint32_t parsed = 0;
    if (parse_u32(*control, parsed)) {
      definition.control = parsed;
    }
  } else {
    const std::string control_text = param.child_text("ParameterControlType");
    std::uint32_t parsed = 0;
    if (!control_text.empty() && parse_u32(control_text, parsed)) {
      definition.control = parsed;
    }
  }
  if (const std::string lower = param.child_text("LowerBound");
      !lower.empty()) {
    if (parse_double(lower, definition.bounds.lower)) {
      definition.bounds.has_lower = true;
    }
  }
  if (const std::string upper = param.child_text("UpperBound");
      !upper.empty()) {
    if (parse_double(upper, definition.bounds.upper)) {
      definition.bounds.has_upper = true;
    }
  }
  definition.units = param.child_text("UnitsString");
  definition.time_varying = parameter_is_time_varying(param);

  bool decoded_ok = false;
  project::property_value value = read_parameter_value(param, decoded_ok);
  if (!decoded_ok) {
    report.record_dropped(import_finding{
        .kind = "prproj_property_bad_blob",
        .location = location,
        .detail = "parameter value is not valid base64 and was not kept",
    });
    return;
  }

  const bool time_varying = definition.time_varying;
  const project::property_id property_key = definition.id;
  const auto inserted = target.properties.insert(std::move(definition),
                                                 std::move(value));
  if (!inserted.has_value()) {
    report.record_dropped(import_finding{
        .kind = "prproj_duplicate_property_id",
        .location = location,
        .detail = "parameter id " + std::to_string(id) +
                  " appears twice in one object; the second was not kept",
    });
    return;
  }

  if (!time_varying) {
    return;
  }
  // StartKeyframe states the first keyframe as one comma-separated record:
  // position ticks, value, then the fields this reader does not interpret.
  // The file states no interpolation code, so the track keeps the model's
  // hold, which is the vocabulary's own answer for an unknown code.
  project::keyframe_track track;
  const std::string start = trim_ascii(param.child_text("StartKeyframe"));
  bool have_key = false;
  if (!start.empty()) {
    std::string_view rest(start);
    const std::size_t comma = rest.find(',');
    if (comma != std::string_view::npos) {
      std::int64_t ticks = 0;
      const std::string ticks_text = trim_ascii(rest.substr(0, comma));
      rest.remove_prefix(comma + 1U);
      const std::size_t second = rest.find(',');
      const std::string value_text = trim_ascii(rest.substr(0, second));
      double real = 0.0;
      if (parse_i64(ticks_text, ticks) && parse_double(value_text, real) &&
          ticks != kNoKeyframePosition) {
        have_key = track
                       .insert(project::keyframe{
                           .ticks = ticks,
                           .value = project::property_value::real(real),
                           .mode = project::interpolation::hold,
                       })
                       .has_value();
      }
    }
  }
  if (!have_key) {
    const std::string position_text =
        trim_ascii(param.child_text("StartKeyframePosition"));
    const std::string value_text =
        trim_ascii(param.child_text("StartKeyframeValue"));
    std::int64_t ticks = 0;
    double real = 0.0;
    if (parse_i64(position_text, ticks) && parse_double(value_text, real) &&
        ticks != kNoKeyframePosition) {
      have_key = track
                     .insert(project::keyframe{
                         .ticks = ticks,
                         .value = project::property_value::real(real),
                         .mode = project::interpolation::hold,
                     })
                     .has_value();
    }
  }
  if (have_key) {
    tracks.push_back(prproj_keyframe_track{
        .object = 0,
        .property = property_key,
        .track = std::move(track),
    });
  }
}

void collect_object_properties(const xml_node& object_node,
                               const std::string& object_path,
                               project::object& target,
                               import_report& report,
                               std::vector<prproj_keyframe_track>& tracks) {
  // Parameters stated inline, as children of the object element itself.
  for (const xml_node& child : object_node.children) {
    const std::string id_text = parameter_id_text(child);
    if (id_text.empty()) {
      continue;
    }
    const std::string location = object_path + "/" + child.tag;
    std::uint32_t id = 0;
    if (!parse_u32(id_text, id)) {
      report.record_dropped(import_finding{
          .kind = "prproj_property_bad_id",
          .location = location,
          .detail = "parameter id '" + id_text + "' is not an unsigned integer",
      });
      continue;
    }
    add_property(child, id, location, target, report, tracks);
  }

}

struct model_walk_state {
  std::map<std::string, std::size_t> tags;
  std::vector<std::string> class_ids;
  std::unordered_set<std::string> seen_class_ids;
  std::vector<std::pair<bool, std::string>> references;
  std::size_t element_count = 0;
  std::size_t duplicate_object_ids = 0;
  // Clip objects seen anywhere, with the id the file states and the path it
  // sits at, and the track-item objects a <TrackItems> list names. Together
  // they say which clips sit on no timeline at all.
  std::vector<std::tuple<std::string, std::string, std::string>> clip_objects;
  std::vector<std::string> track_item_ids;
};

// One pass over the document. An object is any element that states an ObjectID
// or an ObjectUID, at any depth: this fixture states 819 numeric ids and 20
// GUIDs under <PremiereData>, and only 154 of those elements are first-level,
// so a reader that kept first-level elements alone would leave most references
// dangling.
void walk_model(const xml_node& node, const std::string& path,
                project::object_table::index owner, bool has_owner,
                prproj_model& model, model_walk_state& state,
                const std::unordered_map<std::uint32_t, const xml_node*>&
                    objects_by_id) {
  state.element_count += 1;
  state.tags[node.tag] += 1;

  if (const std::string* class_id_text = node.attr("ClassID");
      class_id_text != nullptr && !class_id_text->empty()) {
    if (state.seen_class_ids.insert(*class_id_text).second) {
      state.class_ids.push_back(*class_id_text);
    }
  }
  if (const std::string* ref = node.attr("ObjectRef"); ref != nullptr) {
    state.references.emplace_back(false, *ref);
  }
  if (const std::string* ref = node.attr("ObjectURef"); ref != nullptr) {
    state.references.emplace_back(true, *ref);
  }

  if (const std::string* encoding = node.attr("Encoding");
      encoding != nullptr && *encoding == "base64") {
    prproj_blob blob;
    blob.tag = node.tag;
    blob.location = path;
    blob.owner = owner;
    blob.has_owner = has_owner;
    const bool decoded = decode_base64(node.text, blob.value.bytes);
    if (const std::string* hash = node.attr("BinaryHash"); hash != nullptr) {
      blob.value.hash = *hash;
    }
    if (decoded) {
      model.blobs.push_back(std::move(blob));
    } else {
      model.timeline.report.record_dropped(import_finding{
          .kind = "prproj_opaque_blob_undecodable",
          .location = path,
          .detail = "base64 payload could not be decoded and was not kept",
      });
    }
  }

  // Content this model recognises but does not type, recorded rather than
  // silently dropped: a keyframe list on a parameter, and an empty <Sequence>
  // marker (four of them sit inside <SequenceSource> in a real file and are not
  // timelines).
  if (node.tag == "TrackItems") {
    for (const xml_node& entry : node.children) {
      if (const std::string* ref = entry.attr("ObjectRef"); ref != nullptr) {
        state.track_item_ids.push_back(*ref);
      }
    }
  }
  if (node.tag == "Keyframes" && !trim_ascii(node.text).empty()) {
    model.timeline.report.record_dropped(import_finding{
        .kind = "prproj_keyframes_not_modelled",
        .location = path,
        .detail = "keyframe list is not modelled; the preserved source keeps "
                  "it unchanged",
    });
  }
  if (node.tag == "Sequence" && node.children.empty()) {
    model.timeline.report.record_dropped(import_finding{
        .kind = "prproj_empty_sequence_marker",
        .location = path,
        .detail = "empty <Sequence> marker is not a timeline",
    });
  }

  project::object_table::index child_owner = owner;
  bool child_has_owner = has_owner;
  const std::string* number_text = node.attr("ObjectID");
  const std::string* guid_text = node.attr("ObjectUID");
  if (number_text != nullptr || guid_text != nullptr) {
    project::object value;
    bool has_number = false;
    bool has_guid = false;
    if (number_text != nullptr) {
      if (parse_u32(*number_text, value.number)) {
        has_number = true;
      } else {
        model.timeline.report.record_dropped(import_finding{
            .kind = "prproj_object_bad_id",
            .location = path,
            .detail = "ObjectID '" + *number_text +
                      "' is not an unsigned integer",
        });
      }
    }
    if (guid_text != nullptr) {
      const auto parsed = project::class_id::parse(*guid_text);
      if (parsed.has_value()) {
        value.guid = parsed.value();
        has_guid = true;
      } else {
        model.timeline.report.record_dropped(import_finding{
            .kind = "prproj_object_bad_guid",
            .location = path,
            .detail = "ObjectUID '" + *guid_text + "' is not a 16-byte GUID",
        });
      }
    }
    if (number_text != nullptr &&
        (node.tag == "VideoClip" || node.tag == "AudioClip")) {
      state.clip_objects.emplace_back(node.tag, *number_text, path);
    }
    if (const std::string* class_text = node.attr("ClassID");
        class_text != nullptr) {
      const auto parsed = project::class_id::parse(*class_text);
      if (parsed.has_value()) {
        value.type = parsed.value();
      } else {
        model.timeline.report.record_dropped(import_finding{
            .kind = "prproj_object_bad_class_id",
            .location = path,
            .detail = "ClassID '" + *class_text + "' is not a 16-byte GUID",
        });
      }
    }
    value.name = node.child_text("Name");
    std::vector<prproj_keyframe_track> object_tracks;
    collect_object_properties(node, path, value, model.timeline.report,
                              object_tracks);

    // Kept before the move: the duplicate path below resolves the row by
    // these ids, and `value` no longer holds them after add() takes it.
    const std::uint32_t object_number = value.number;
    const project::class_id object_guid = value.guid;
    const auto added = model.objects.add(std::move(value));
    if (added.has_value()) {
      const project::object_table::index row = added.value();
      for (prproj_keyframe_track& track : object_tracks) {
        track.object = row;
        model.keyframe_tracks.push_back(std::move(track));
      }
      if (has_number && has_guid) {
        model.dual_objects += 1;
      } else if (has_number) {
        model.numeric_objects += 1;
      } else {
        model.guid_objects += 1;
      }
      child_owner = row;
      child_has_owner = true;
    } else {
      // The table keeps one row per id. The fixture states 135 ids twice, so a
      // duplicate is data, not corruption: the first row wins and the count is
      // reported once below. The duplicate occurrence still sits inside that
      // row's object for ownership purposes: a <Params> list under a repeated
      // ObjectID (the fixture's StereoToStereoPanProcessor 89 is one) states
      // properties of the row the table already holds, so the walk resolves
      // the id to its row and keeps descending as that row's owner.
      state.duplicate_object_ids += 1;
      if (has_number) {
        if (const auto row = model.objects.resolve(
                project::object_ref::numeric_ref(object_number));
            row.has_value()) {
          child_owner = row.value();
          child_has_owner = true;
        }
      } else if (has_guid) {
        if (const auto row = model.objects.resolve(
                project::object_ref::guid_ref(object_guid));
            row.has_value()) {
          child_owner = row.value();
          child_has_owner = true;
        }
      }
    }
  }

  // Parameters stated as objects of their own: a component lists them under
  // <Params> as <Param Index="n" ObjectRef="m"/> and the referenced element
  // (an AudioComponentParam in the fixture) carries the parameter's fields.
  // The <Params> list sits under elements that state no ObjectID of their
  // own (Component, AudioComponent), so the properties belong to the
  // nearest owning object the walk is inside. The property's identity is
  // the ParameterID the parameter element states when it states one; the
  // fixture's parameter elements state none, and there the identity is the
  // Index the file itself states for that slot in the component's parameter
  // list, which is file data, not an invented id.
  if (node.tag == "Params" && child_has_owner) {
    for (const xml_node& param_ref : node.children) {
      if (param_ref.tag != "Param") {
        continue;
      }
      const std::string location = path + "/Param";
      const std::string* ref_text = param_ref.attr("ObjectRef");
      std::uint32_t ref = 0;
      if (ref_text == nullptr || !parse_u32(*ref_text, ref)) {
        continue;
      }
      const auto found = objects_by_id.find(ref);
      if (found == objects_by_id.end()) {
        continue;
      }
      const xml_node& param = *found->second;
      const std::string id_text = parameter_id_text(param);
      std::uint32_t id = 0;
      if (!id_text.empty()) {
        if (!parse_u32(id_text, id)) {
          model.timeline.report.record_dropped(import_finding{
              .kind = "prproj_property_bad_id",
              .location = location,
              .detail = "parameter id '" + id_text +
                        "' is not an unsigned integer",
          });
          continue;
        }
      } else if (const std::string* index_text = param_ref.attr("Index");
                 index_text == nullptr || !parse_u32(*index_text, id)) {
        model.timeline.report.record_dropped(import_finding{
            .kind = "prproj_property_no_id",
            .location = location,
            .detail = "parameter object " + *ref_text +
                      " states no ParameterID and its Param slot states no "
                      "Index, so the property cannot be keyed",
        });
        continue;
      }
      std::vector<prproj_keyframe_track> param_tracks;
      add_property(param, id, location, model.objects.at(child_owner),
                   model.timeline.report, param_tracks);
      for (prproj_keyframe_track& track : param_tracks) {
        track.object = child_owner;
        model.keyframe_tracks.push_back(std::move(track));
      }
    }
  }

  for (const xml_node& child : node.children) {
    walk_model(child, path + "/" + child.tag, child_owner, child_has_owner,
               model, state, objects_by_id);
  }
}

// Builds the project model from a parsed <PremiereData> root. Every element the
// model does not keep ends up in timeline.report.dropped with its tag and its
// location.
void build_prproj_model(const xml_node& root, prproj_model& model) {
  // First occurrence of each numeric ObjectID, so a <Param ObjectRef> can be
  // resolved to the parameter element it names. First wins, matching the
  // object table's own duplicate rule.
  std::unordered_map<std::uint32_t, const xml_node*> objects_by_id;
  std::vector<const xml_node*> pending{&root};
  while (!pending.empty()) {
    const xml_node* node = pending.back();
    pending.pop_back();
    if (const std::string* number_text = node->attr("ObjectID");
        number_text != nullptr) {
      std::uint32_t number = 0;
      if (parse_u32(*number_text, number)) {
        objects_by_id.emplace(number, node);
      }
    }
    for (const xml_node& child : node->children) {
      pending.push_back(&child);
    }
  }

  model_walk_state state;
  walk_model(root, "PremiereData", 0, false, model, state, objects_by_id);

  model.element_count = state.element_count > 0 ? state.element_count - 1U : 0U;
  model.class_ids = std::move(state.class_ids);
  model.tag_counts.assign(state.tags.begin(), state.tags.end());
  model.reference_count = state.references.size();

  if (!state.clip_objects.empty() && !state.track_item_ids.empty()) {
    // Everything reachable from a track item is on a timeline. Anything else
    // is a clip the file states but no timeline shows: Premiere keeps them in
    // the project, this model has no place for them, and the preserved source
    // carries them unchanged. Saying so is the difference between a documented
    // gap and a silent one.
    std::unordered_set<std::uint32_t> reachable;
    std::vector<std::pair<std::uint32_t, int>> worklist;
    for (const std::string& id_text : state.track_item_ids) {
      std::uint32_t id = 0;
      if (parse_u32(id_text, id) && reachable.insert(id).second) {
        worklist.emplace_back(id, 0);
      }
    }
    while (!worklist.empty()) {
      const auto [id, depth] = worklist.back();
      worklist.pop_back();
      if (depth >= 4) {
        continue;
      }
      const auto it = objects_by_id.find(id);
      if (it == objects_by_id.end()) {
        continue;
      }
      std::vector<const xml_node*> stack{it->second};
      while (!stack.empty()) {
        const xml_node* node = stack.back();
        stack.pop_back();
        if (const std::string* ref = node->attr("ObjectRef"); ref != nullptr) {
          std::uint32_t next = 0;
          if (parse_u32(*ref, next) && reachable.insert(next).second) {
            worklist.emplace_back(next, depth + 1);
          }
        }
        for (const xml_node& child : node->children) {
          stack.push_back(&child);
        }
      }
    }

    std::size_t off_timeline = 0;
    std::string examples;
    for (const auto& [tag, id, path] : state.clip_objects) {
      std::uint32_t number = 0;
      if (!parse_u32(id, number) || reachable.count(number) != 0U) {
        continue;
      }
      ++off_timeline;
      if (examples.size() < 200) {
        if (!examples.empty()) {
          examples += ", ";
        }
        examples += path;
      }
    }
    if (off_timeline > 0) {
      model.timeline.report.record_dropped(import_finding{
          .kind = "prproj_offtimeline_clip",
          .location = "PremiereData",
          .detail = std::to_string(off_timeline) +
                    " VideoClip/AudioClip object(s) are reachable from no track "
                    "item, so no timeline shows them and this model does not "
                    "keep them; the preserved source carries them unchanged. "
                    "First: " + examples,
      });
    }
  }

  if (state.duplicate_object_ids > 0) {
    model.timeline.report.record_dropped(import_finding{
        .kind = "prproj_duplicate_object_id",
        .location = "PremiereData",
        .detail = std::to_string(state.duplicate_object_ids) +
                  " elements state an ObjectID the table already holds; the "
                  "first row for each id was kept",
    });
  }

  for (const auto& [is_guid, text] : state.references) {
    project::object_ref reference;
    if (is_guid) {
      const auto parsed = project::class_id::parse(text);
      if (!parsed.has_value()) {
        model.unresolved_references += 1;
        continue;
      }
      reference = project::object_ref::guid_ref(parsed.value());
    } else {
      std::uint32_t number = 0;
      if (!parse_u32(text, number)) {
        model.unresolved_references += 1;
        continue;
      }
      reference = project::object_ref::numeric_ref(number);
    }
    if (!model.objects.resolve(reference).has_value()) {
      model.unresolved_references += 1;
    }
  }
}

}  // namespace

qcore::result<prproj_model> read_prproj_model_xml(std::string_view xml) {
  const auto parsed_xml = parse_xml(xml);
  if (!parsed_xml.has_value()) {
    return qcore::result<prproj_model>::err(parsed_xml.error());
  }
  const xml_node& root = parsed_xml.value();
  if (root.tag != "PremiereData") {
    return qcore::result<prproj_model>::err(make_error(
        errors::kMalformedXml,
        "prproj: expected root <PremiereData>, got <" + root.tag + ">"));
  }
  const std::string* version = root.attr("Version");
  if (version == nullptr || version->empty()) {
    return qcore::result<prproj_model>::err(make_error(
        errors::kMissingField,
        "prproj: <PremiereData> missing Version attribute"));
  }
  std::int64_t version_number = 0;
  if (!parse_i64(*version, version_number) ||
      version_number < static_cast<std::int64_t>(kMinSupportedPrprojVersion)) {
    return qcore::result<prproj_model>::err(make_error(
        errors::kUnsupportedVersion,
        "prproj: PremiereData Version '" + *version +
            "' is below the oldest version this reader understands (" +
            std::to_string(kMinSupportedPrprojVersion) + ")"));
  }

  prproj_model model;
  model.timeline.source_format = "prproj";
  model.timeline.source_version = *version;
  if (static_cast<std::uint32_t>(version_number) > kMaxSupportedPrprojVersion) {
    model.timeline.report.record_dropped(import_finding{
        .kind = "prproj_newer_version",
        .location = "PremiereData",
        .detail = "PremiereData Version " + *version +
                  " is newer than the version this reader was written against (" +
                  std::to_string(kMaxSupportedPrprojVersion) +
                  "); known elements were parsed and everything else is "
                  "carried unchanged in the preserved source",
    });
  }
  build_prproj_model(root, model);
  return qcore::result<prproj_model>::ok(std::move(model));
}

qcore::result<prproj_model> read_prproj_model(
    std::span<const std::uint8_t> gzip_bytes) {
  const auto xml_string = gunzip_verified(gzip_bytes);
  if (!xml_string.has_value()) {
    return qcore::result<prproj_model>::err(xml_string.error());
  }
  auto model_result = read_prproj_model_xml(xml_string.value());
  if (!model_result.has_value()) {
    return qcore::result<prproj_model>::err(model_result.error());
  }
  // The flat timeline view is the existing reader's, unchanged, so this change
  // does not touch the audited path. Two passes over an inflated payload of at
  // most kMaxPrprojUncompressedBytes is the cost of keeping that path intact
  // in the same change; the model is what item 4 adds.
  const auto timeline = read_prproj(gzip_bytes);
  if (!timeline.has_value()) {
    return qcore::result<prproj_model>::err(timeline.error());
  }
  prproj_model model = std::move(model_result).value();
  // The model pass's own findings survive the flat view replacing `timeline`;
  // they describe what the model could not type, which the flat reader never
  // looks at.
  std::vector<import_finding> model_findings =
      std::move(model.timeline.report.dropped);
  model.timeline = timeline.value();
  for (import_finding& finding : model_findings) {
    model.timeline.report.record_dropped(std::move(finding));
  }
  return qcore::result<prproj_model>::ok(std::move(model));
}

}  // namespace qcore::interchange
