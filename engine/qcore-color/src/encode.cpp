// qcore::color::encode — real still-image encoders backed by qcore-image
// (ORDER 64 Stage 6).
#include "qcore/color/encode.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <utility>
#include <vector>

#include "qcore/color/colour_space.hpp"
#include "qcore/color/errors.hpp"
#include "qcore/image/document.hpp"
#include "qcore/image/jpeg.hpp"
#include "qcore/image/png.hpp"
#include "qcore/image/psd.hpp"
#include "qcore/image/tiff.hpp"

namespace qcore::color {
namespace {

std::uint8_t quantize_u8(float encoded) noexcept {
  const float clamped = std::clamp(encoded, 0.0F, 1.0F);
  return static_cast<std::uint8_t>(std::lround(clamped * 255.0F));
}

std::uint16_t quantize_u16(float encoded) noexcept {
  const float clamped = std::clamp(encoded, 0.0F, 1.0F);
  return static_cast<std::uint16_t>(std::lround(clamped * 65535.0F));
}

qcore::image::image_document build_document(const linear_image& image,
                                            qcore::image::bit_depth depth,
                                            working_space out_space,
                                            qcore::image::format_id fmt_id) {
  qcore::image::image_document doc;
  doc.width = image.width;
  doc.height = image.height;
  doc.mode = qcore::image::color_mode::rgb;
  doc.depth = depth;
  doc.source_format = fmt_id;

  qcore::image::layer layer;
  layer.id = 1;
  layer.kind = qcore::image::layer_kind::raster;
  layer.name = "Graded";
  layer.visible = true;
  layer.opacity = 255;
  layer.blend = qcore::image::blend_mode::normal;
  layer.width = image.width;
  layer.height = image.height;
  layer.channel_count = 4;

  const std::size_t pixel_count =
      static_cast<std::size_t>(image.width) * static_cast<std::size_t>(image.height);
  const std::size_t bps = qcore::image::bytes_per_sample(depth);
  layer.pixels.resize(pixel_count * 4U * bps);

  for (std::size_t p = 0; p < pixel_count; ++p) {
    const float r_lin = image.rgba[p * 4U + 0];
    const float g_lin = image.rgba[p * 4U + 1];
    const float b_lin = image.rgba[p * 4U + 2];
    const float a = std::clamp(image.rgba[p * 4U + 3], 0.0F, 1.0F);

    if (depth == qcore::image::bit_depth::bits8) {
      layer.pixels[p * 4U + 0] = quantize_u8(linear_to_encoded(r_lin, out_space));
      layer.pixels[p * 4U + 1] = quantize_u8(linear_to_encoded(g_lin, out_space));
      layer.pixels[p * 4U + 2] = quantize_u8(linear_to_encoded(b_lin, out_space));
      layer.pixels[p * 4U + 3] = quantize_u8(a);
    } else if (depth == qcore::image::bit_depth::bits16) {
      const std::uint16_t vals[4] = {
          quantize_u16(linear_to_encoded(r_lin, out_space)),
          quantize_u16(linear_to_encoded(g_lin, out_space)),
          quantize_u16(linear_to_encoded(b_lin, out_space)),
          quantize_u16(a),
      };
      for (std::size_t c = 0; c < 4; ++c) {
        const std::size_t off = (p * 4U + c) * 2U;
        layer.pixels[off + 0] = static_cast<std::uint8_t>((vals[c] >> 8U) & 0xFFU);
        layer.pixels[off + 1] = static_cast<std::uint8_t>(vals[c] & 0xFFU);
      }
    } else {
      const float vals[4] = {r_lin, g_lin, b_lin, a};
      for (std::size_t c = 0; c < 4; ++c) {
        const std::size_t off = (p * 4U + c) * 4U;
        std::memcpy(&layer.pixels[off], &vals[c], sizeof(float));
      }
    }
  }

  doc.layers.push_back(std::move(layer));
  return doc;
}

}  // namespace

qcore::result<encoded_output> encode_output(
    const linear_image& image, const output_descriptor& descriptor) {
  if (!image.valid()) {
    return qcore::result<encoded_output>::err(errors::make_error(
        errors::kInvalidImage, "cannot encode invalid linear_image"));
  }
  if (!is_supported_output_format(descriptor.format)) {
    return qcore::result<encoded_output>::err(errors::make_error(
        errors::kUnsupportedOutputFormat,
        "unsupported output format: " + descriptor.format));
  }

  qcore::result<std::vector<std::uint8_t>> encoded =
      qcore::result<std::vector<std::uint8_t>>::err(
          errors::make_error(errors::kInternal, "uninitialized encoder"));
  std::uint32_t out_bits = 8;

  if (descriptor.format == "png16") {
    out_bits = 16;
    const auto doc = build_document(image, qcore::image::bit_depth::bits16,
                                    descriptor.space, qcore::image::format_id::png);
    encoded = qcore::image::encode_png(doc);
  } else if (descriptor.format == "png8") {
    out_bits = 8;
    const auto doc = build_document(image, qcore::image::bit_depth::bits8,
                                    descriptor.space, qcore::image::format_id::png);
    encoded = qcore::image::encode_png(doc);
  } else if (descriptor.format == "tiff16") {
    out_bits = 16;
    const auto doc = build_document(image, qcore::image::bit_depth::bits16,
                                    descriptor.space, qcore::image::format_id::tiff);
    encoded = qcore::image::encode_tiff(doc);
  } else if (descriptor.format == "psd16") {
    out_bits = 16;
    const auto doc = build_document(image, qcore::image::bit_depth::bits16,
                                    descriptor.space, qcore::image::format_id::psd);
    encoded = qcore::image::encode_psd(doc);
  } else if (descriptor.format == "psd32f") {
    out_bits = 32;
    const auto doc = build_document(image, qcore::image::bit_depth::bits32,
                                    descriptor.space, qcore::image::format_id::psd);
    encoded = qcore::image::encode_psd(doc);
  } else if (descriptor.format == "jpeg8") {
    out_bits = 8;
    const auto doc = build_document(image, qcore::image::bit_depth::bits8,
                                    descriptor.space, qcore::image::format_id::jpeg);
    qcore::image::jpeg_encode_options jpeg_opts;
    jpeg_opts.quality = static_cast<int>(descriptor.jpeg_quality);
    encoded = qcore::image::encode_jpeg(doc, jpeg_opts);
  }

  if (!encoded.has_value()) {
    return qcore::result<encoded_output>::err(errors::make_error(
        errors::kEncodeFailed,
        "encoder failed for format '" + descriptor.format + "': " +
            encoded.error().message));
  }

  encoded_output out;
  out.format = descriptor.format;
  out.width = image.width;
  out.height = image.height;
  out.bit_depth = out_bits;
  out.space = descriptor.space;
  out.bytes = std::move(encoded).take_value();
  return qcore::result<encoded_output>::ok(std::move(out));
}

}  // namespace qcore::color
