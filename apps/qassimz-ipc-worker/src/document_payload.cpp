// apps/qassimz-ipc-worker — portable image.open_document payload encoder
// and handler (ORDER 57).
#include "document_payload.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qcore/image/format_errors.hpp"
#include "qcore/image/identify.hpp"
#include "qcore/json/json.hpp"
#include "qcore/path_text.hpp"

namespace qassimz::worker {
namespace {

std::vector<std::uint8_t> to_bytes(const std::string& text) {
  return std::vector<std::uint8_t>(text.begin(), text.end());
}

std::string sanitize_one_line(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (const char ch : text) {
    if (ch == '\r' || ch == '\n') {
      out.push_back(' ');
    } else {
      out.push_back(ch);
    }
  }
  return out;
}

struct layer_append_state {
  qcore::json::value::object_type* fields = nullptr;
  std::size_t index = 0;
};

void append_layers_dfs(const std::vector<qcore::image::layer>& layers,
                       std::size_t depth, layer_append_state& state) {
  for (const qcore::image::layer& entry : layers) {
    const std::string prefix = "layer." + std::to_string(state.index) + ".";
    state.index += 1;

    state.fields->emplace_back(prefix + "name",
                               qcore::json::value::string(entry.name));
    state.fields->emplace_back(
        prefix + "kind",
        qcore::json::value::string(std::string(layer_kind_name(entry.kind))));
    state.fields->emplace_back(prefix + "visible",
                               qcore::json::value::boolean(entry.visible));
    state.fields->emplace_back(
        prefix + "opacity",
        qcore::json::value::unsigned_integer(entry.opacity));
    state.fields->emplace_back(
        prefix + "blend",
        qcore::json::value::string(std::string(blend_mode_name(entry.blend))));
    state.fields->emplace_back(
        prefix + "depth",
        qcore::json::value::unsigned_integer(static_cast<std::uint64_t>(depth)));

    if (!entry.children.empty()) {
      append_layers_dfs(entry.children, depth + 1, state);
    }
  }
}

}  // namespace

std::string_view colour_mode_name(qcore::image::color_mode mode) {
  switch (mode) {
    case qcore::image::color_mode::rgb:
      return "rgb";
    case qcore::image::color_mode::grayscale:
      return "grayscale";
    case qcore::image::color_mode::cmyk:
      return "cmyk";
    case qcore::image::color_mode::lab:
      return "lab";
  }
  return "rgb";
}

std::string_view layer_kind_name(qcore::image::layer_kind kind) {
  switch (kind) {
    case qcore::image::layer_kind::raster:
      return "raster";
    case qcore::image::layer_kind::group:
      return "group";
    case qcore::image::layer_kind::text:
      return "text";
    case qcore::image::layer_kind::adjustment:
      return "adjustment";
  }
  return "raster";
}

std::string_view blend_mode_name(qcore::image::blend_mode blend) {
  switch (blend) {
    case qcore::image::blend_mode::normal:
      return "normal";
    case qcore::image::blend_mode::multiply:
      return "multiply";
    case qcore::image::blend_mode::screen:
      return "screen";
    case qcore::image::blend_mode::overlay:
      return "overlay";
    case qcore::image::blend_mode::darken:
      return "darken";
    case qcore::image::blend_mode::lighten:
      return "lighten";
    case qcore::image::blend_mode::color_dodge:
      return "color_dodge";
    case qcore::image::blend_mode::color_burn:
      return "color_burn";
    case qcore::image::blend_mode::hard_light:
      return "hard_light";
    case qcore::image::blend_mode::soft_light:
      return "soft_light";
    case qcore::image::blend_mode::difference:
      return "difference";
    case qcore::image::blend_mode::exclusion:
      return "exclusion";
    case qcore::image::blend_mode::hue:
      return "hue";
    case qcore::image::blend_mode::saturation:
      return "saturation";
    case qcore::image::blend_mode::color:
      return "color";
    case qcore::image::blend_mode::luminosity:
      return "luminosity";
    case qcore::image::blend_mode::pass_through:
      return "pass_through";
  }
  return "normal";
}

std::string_view image_error_code_name(int error_code) {
  switch (error_code) {
    case qcore::image::errors::kInvalidDocument:
      return "invalid_document";
    case qcore::image::errors::kBadFormat:
      return "bad_format";
    case qcore::image::errors::kUnsupportedFeature:
      return "unsupported_feature";
    case qcore::image::errors::kLimitExceeded:
      return "limit_exceeded";
    case qcore::image::errors::kCompressionError:
      return "compression_error";
    case qcore::image::errors::kRecognisedNotRendered:
      return "recognised_not_rendered";
    default:
      return "internal";
  }
}

bool validate_open_document_payload(const std::vector<std::uint8_t>& payload) {
  if (payload.empty()) {
    return false;
  }
  const std::string text(payload.begin(), payload.end());
  const qcore::result<qcore::json::value> parsed = qcore::json::parse(text);
  if (!parsed.has_value() || !parsed.value().is_object()) {
    return false;
  }
  const qcore::json::value::object_type& obj = parsed.value().as_object();
  if (obj.size() != 1 || obj[0].first != "path") {
    return false;
  }
  if (!obj[0].second.is_string()) {
    return false;
  }
  const std::string& path = obj[0].second.as_string();
  return !path.empty() && path.size() <= kMaxPathBytes;
}

std::vector<std::uint8_t> encode_document_error(document_error_reply error) {
  qcore::json::value::object_type fields;
  fields.reserve(3);
  fields.emplace_back("ok", qcore::json::value::boolean(false));
  fields.emplace_back("code",
                      qcore::json::value::string(std::string(error.code)));
  fields.emplace_back(
      "message", qcore::json::value::string(sanitize_one_line(error.message)));
  return to_bytes(qcore::json::value::object(std::move(fields)).to_string());
}

std::vector<std::uint8_t> encode_document_reply(
    const qcore::image::image_document& doc) {
  const std::size_t total_layers = doc.total_layer_count();
  qcore::json::value::object_type fields;
  fields.reserve(9 + (total_layers * 6));

  fields.emplace_back("ok", qcore::json::value::boolean(true));
  fields.emplace_back("width", qcore::json::value::unsigned_integer(doc.width));
  fields.emplace_back("height",
                      qcore::json::value::unsigned_integer(doc.height));
  fields.emplace_back(
      "colour_mode",
      qcore::json::value::string(std::string(colour_mode_name(doc.mode))));
  fields.emplace_back("bit_depth",
                      qcore::json::value::unsigned_integer(
                          static_cast<std::uint64_t>(doc.depth)));
  fields.emplace_back("source_format",
                      qcore::json::value::string(std::string(
                          qcore::image::format_name(doc.source_format))));
  fields.emplace_back("read_only", qcore::json::value::boolean(doc.read_only));
  fields.emplace_back(
      "read_only_warning",
      qcore::json::value::string(doc.read_only ? doc.read_only_warning
                                               : std::string{}));
  fields.emplace_back("layer_count",
                      qcore::json::value::unsigned_integer(
                          static_cast<std::uint64_t>(total_layers)));

  layer_append_state state;
  state.fields = &fields;
  append_layers_dfs(doc.layers, 0, state);

  const std::string encoded =
      qcore::json::value::object(std::move(fields)).to_string();
  if (encoded.size() > kMaxReplyBytes) {
    return encode_document_error(
        {"too_many_layers",
         "document layer metadata exceeds 60 KiB reply limit"});
  }
  return to_bytes(encoded);
}

qcore::result<std::vector<std::uint8_t>> handle_open_document(
    const std::vector<std::uint8_t>& payload) {
  const std::string text(payload.begin(), payload.end());
  const qcore::result<qcore::json::value> parsed = qcore::json::parse(text);
  if (!parsed.has_value() || !parsed.value().is_object()) {
    return qcore::result<std::vector<std::uint8_t>>::ok(
        encode_document_error({"internal", "invalid request payload"}));
  }
  const qcore::json::value* path_val = parsed.value().find("path");
  if (path_val == nullptr || !path_val->is_string()) {
    return qcore::result<std::vector<std::uint8_t>>::ok(
        encode_document_error({"internal", "missing path field"}));
  }

  const std::string& requested_path = path_val->as_string();
  const std::filesystem::path fs_path = qcore::path_from_utf8(requested_path);
  // One absolute-path rule for the whole tree (qcore::is_absolute_path_utf8):
  // std::filesystem::path::is_absolute would refuse a Windows drive path on
  // POSIX and a rooted "/x" path on Windows, which is not what the host and
  // the containment check next to it mean by "absolute".
  if (!qcore::is_absolute_path_utf8(requested_path)) {
    return qcore::result<std::vector<std::uint8_t>>::ok(
        encode_document_error({"file_unreadable", "path must be absolute"}));
  }

  std::error_code ec;
  const bool exists = std::filesystem::exists(fs_path, ec);
  if (ec) {
    return qcore::result<std::vector<std::uint8_t>>::ok(encode_document_error(
        {"file_unreadable", "document path could not be queried"}));
  }
  if (!exists) {
    return qcore::result<std::vector<std::uint8_t>>::ok(encode_document_error(
        {"file_not_found", "document file does not exist"}));
  }
  if (!std::filesystem::is_regular_file(fs_path, ec) || ec) {
    return qcore::result<std::vector<std::uint8_t>>::ok(encode_document_error(
        {"file_unreadable", "document path is not a regular file"}));
  }
  const std::uintmax_t size = std::filesystem::file_size(fs_path, ec);
  if (ec) {
    return qcore::result<std::vector<std::uint8_t>>::ok(encode_document_error(
        {"file_unreadable", "document size could not be read"}));
  }
  if (size > kMaxDocumentBytes) {
    return qcore::result<std::vector<std::uint8_t>>::ok(encode_document_error(
        {"file_too_large", "document exceeds 256 MiB limit"}));
  }

  std::ifstream input(fs_path, std::ios::binary);
  if (!input.good()) {
    return qcore::result<std::vector<std::uint8_t>>::ok(encode_document_error(
        {"file_unreadable", "document file could not be opened"}));
  }
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
  if (size > 0) {
    input.read(reinterpret_cast<char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
    if (!input) {
      return qcore::result<std::vector<std::uint8_t>>::ok(encode_document_error(
          {"file_unreadable", "document file could not be read completely"}));
    }
  }

  const qcore::result<qcore::image::image_document> opened =
      qcore::image::open_image_document(
          std::span<const std::uint8_t>(bytes.data(), bytes.size()));
  if (!opened.has_value()) {
    return qcore::result<std::vector<std::uint8_t>>::ok(encode_document_error(
        {image_error_code_name(opened.error().code), opened.error().message}));
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(
      encode_document_reply(opened.value()));
}

}  // namespace qassimz::worker
