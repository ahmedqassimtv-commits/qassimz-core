// qcore::image::png implementation on pinned zlib (ORDER 56 Commit 2).
#include "qcore/image/png.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "detail/zlib_util.hpp"
#include "qcore/error.hpp"
#include "qcore/image/format_errors.hpp"

namespace qcore::image {

namespace {

constexpr std::array<std::uint8_t, 8> kPngSignature = {
    0x89U, 0x50U, 0x4EU, 0x47U, 0x0DU, 0x0AU, 0x1AU, 0x0AU};

constexpr std::uint32_t kMaxPngDim = 65536U;

std::uint32_t read_be32(const std::uint8_t* p) {
  return (static_cast<std::uint32_t>(p[0]) << 24U) |
         (static_cast<std::uint32_t>(p[1]) << 16U) |
         (static_cast<std::uint32_t>(p[2]) << 8U) |
         static_cast<std::uint32_t>(p[3]);
}

void write_be32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
}

void append_chunk(std::vector<std::uint8_t>& out,
                  const std::array<std::uint8_t, 4>& type,
                  std::span<const std::uint8_t> data) {
  write_be32(out, static_cast<std::uint32_t>(data.size()));
  const std::size_t type_pos = out.size();
  out.insert(out.end(), type.begin(), type.end());
  out.insert(out.end(), data.begin(), data.end());
  const std::uint32_t crc = detail::compute_crc32(
      std::span<const std::uint8_t>(out.data() + type_pos, 4U + data.size()));
  write_be32(out, crc);
}

std::uint8_t paeth_predictor(int a, int b, int c) {
  const int p = a + b - c;
  const int pa = std::abs(p - a);
  const int pb = std::abs(p - b);
  const int pc = std::abs(p - c);
  if (pa <= pb && pa <= pc) {
    return static_cast<std::uint8_t>(a);
  }
  if (pb <= pc) {
    return static_cast<std::uint8_t>(b);
  }
  return static_cast<std::uint8_t>(c);
}

struct unfilter_spec {
  std::uint32_t height = 0;
  std::size_t bpp_bytes = 0;
  std::size_t row_bytes = 0;
};

qcore::result<std::vector<std::uint8_t>> unfilter_pass(
    std::span<const std::uint8_t> raw,
    std::size_t& offset,
    unfilter_spec spec) {
  std::vector<std::uint8_t> out(
      static_cast<std::size_t>(spec.height) * spec.row_bytes, 0U);
  for (std::uint32_t y = 0; y < spec.height; ++y) {
    if (offset + 1U + spec.row_bytes > raw.size()) {
      return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
          errors::kBadFormat, "PNG IDAT stream truncated in scanline",
          "image"));
    }
    const std::uint8_t filter = raw[offset++];
    const std::uint8_t* src = raw.data() + offset;
    offset += spec.row_bytes;
    std::uint8_t* dst =
        out.data() + static_cast<std::size_t>(y) * spec.row_bytes;
    const std::uint8_t* prev =
        (y > 0)
            ? (out.data() + static_cast<std::size_t>(y - 1U) * spec.row_bytes)
            : nullptr;
    for (std::size_t x = 0; x < spec.row_bytes; ++x) {
      const int left = (x >= spec.bpp_bytes) ? dst[x - spec.bpp_bytes] : 0;
      const int up = (prev != nullptr) ? prev[x] : 0;
      const int up_left = (prev != nullptr && x >= spec.bpp_bytes)
                              ? prev[x - spec.bpp_bytes]
                              : 0;
      int val = src[x];
      switch (filter) {
        case 0:
          break;
        case 1:
          val = (val + left) & 0xFF;
          break;
        case 2:
          val = (val + up) & 0xFF;
          break;
        case 3:
          val = (val + ((left + up) >> 1)) & 0xFF;
          break;
        case 4:
          val = (val + static_cast<int>(paeth_predictor(left, up, up_left))) &
                0xFF;
          break;
        default:
          return qcore::result<std::vector<std::uint8_t>>::err(
              qcore::make_error(errors::kBadFormat,
                                "PNG scanline uses unknown filter type",
                                "image"));
      }
      dst[x] = static_cast<std::uint8_t>(val);
    }
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
}

}  // namespace

qcore::result<image_document> decode_png(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < 8U ||
      std::memcmp(bytes.data(), kPngSignature.data(), 8U) != 0) {
    return qcore::result<image_document>::err(
        qcore::make_error(errors::kBadFormat, "invalid PNG signature", "image"));
  }

  std::size_t pos = 8U;
  bool saw_ihdr = false;
  bool saw_iend = false;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint8_t depth_bits = 0;
  std::uint8_t color_type = 0;
  std::uint8_t interlace = 0;

  std::vector<std::uint8_t> idat;
  std::vector<std::uint8_t> plte;
  std::vector<std::uint8_t> trns;
  std::vector<std::uint8_t> icc_profile;
  std::vector<std::uint8_t> exif_data;
  std::vector<preserved_block> preserved;

  while (pos + 12U <= bytes.size()) {
    const std::uint32_t length = read_be32(bytes.data() + pos);
    const std::size_t type_pos = pos + 4U;
    const std::size_t data_pos = pos + 8U;
    if (data_pos + length + 4U > bytes.size()) {
      return qcore::result<image_document>::err(
          qcore::make_error(errors::kBadFormat, "truncated PNG chunk", "image"));
    }
    const std::uint32_t stored_crc = read_be32(bytes.data() + data_pos + length);
    const std::uint32_t calc_crc = detail::compute_crc32(
        bytes.subspan(type_pos, 4U + static_cast<std::size_t>(length)));
    if (stored_crc != calc_crc) {
      return qcore::result<image_document>::err(qcore::make_error(
          errors::kBadFormat, "PNG chunk CRC mismatch", "image"));
    }

    const std::string tag(reinterpret_cast<const char*>(bytes.data() + type_pos),
                          4U);
    const auto payload = bytes.subspan(data_pos, length);
    pos = data_pos + length + 4U;

    if (tag == "IHDR") {
      if (saw_ihdr || length != 13U) {
        return qcore::result<image_document>::err(qcore::make_error(
            errors::kBadFormat, "invalid or duplicate PNG IHDR", "image"));
      }
      width = read_be32(payload.data());
      height = read_be32(payload.data() + 4U);
      depth_bits = payload[8];
      color_type = payload[9];
      const std::uint8_t comp = payload[10];
      const std::uint8_t filt = payload[11];
      interlace = payload[12];
      if (width == 0 || height == 0 || width > kMaxPngDim ||
          height > kMaxPngDim || comp != 0U || filt != 0U || interlace > 1U) {
        return qcore::result<image_document>::err(qcore::make_error(
            errors::kBadFormat, "invalid PNG IHDR parameters", "image"));
      }
      if (depth_bits != 8U && depth_bits != 16U) {
        return qcore::result<image_document>::err(qcore::make_error(
            errors::kUnsupportedFeature,
            "PNG bit depth must be 8 or 16 in this codec", "image"));
      }
      if (color_type != 0U && color_type != 2U && color_type != 3U &&
          color_type != 4U && color_type != 6U) {
        return qcore::result<image_document>::err(qcore::make_error(
            errors::kBadFormat, "invalid PNG color type", "image"));
      }
      if (color_type == 3U && depth_bits != 8U) {
        return qcore::result<image_document>::err(qcore::make_error(
            errors::kBadFormat, "indexed PNG must use 8-bit samples", "image"));
      }
      saw_ihdr = true;
    } else if (tag == "PLTE") {
      plte.assign(payload.begin(), payload.end());
    } else if (tag == "tRNS") {
      trns.assign(payload.begin(), payload.end());
    } else if (tag == "IDAT") {
      idat.insert(idat.end(), payload.begin(), payload.end());
    } else if (tag == "iCCP") {
      const auto nul = std::find(payload.begin(), payload.end(), 0U);
      if (nul != payload.end() &&
          static_cast<std::size_t>(nul - payload.begin()) + 2U <=
              payload.size()) {
        const std::size_t z_off =
            static_cast<std::size_t>(nul - payload.begin()) + 2U;
        auto inflated = detail::zlib_decompress(payload.subspan(z_off));
        if (inflated.has_value()) {
          icc_profile = std::move(inflated).take_value();
        }
      }
    } else if (tag == "eXIf") {
      exif_data.assign(payload.begin(), payload.end());
    } else if (tag == "IEND") {
      saw_iend = true;
      break;
    } else {
      preserved.push_back(preserved_block{
          tag, "png_chunk",
          std::vector<std::uint8_t>(payload.begin(), payload.end())});
    }
  }

  if (!saw_ihdr || !saw_iend || idat.empty()) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "PNG missing IHDR, IDAT, or IEND", "image"));
  }

  auto raw_res = detail::zlib_decompress(idat);
  if (!raw_res.has_value()) {
    return qcore::result<image_document>::err(raw_res.error());
  }
  const auto raw = std::move(raw_res).take_value();

  std::uint32_t src_channels = 4U;
  color_mode out_mode = color_mode::rgb;
  std::uint32_t out_channels = 4U;
  switch (color_type) {
    case 0:
      src_channels = 1U;
      out_mode = color_mode::grayscale;
      out_channels = 1U;
      break;
    case 2:
      src_channels = 3U;
      out_mode = color_mode::rgb;
      out_channels = 3U;
      break;
    case 3:
      src_channels = 1U;
      out_mode = color_mode::rgb;
      out_channels = 4U;
      break;
    case 4:
      src_channels = 2U;
      out_mode = color_mode::grayscale;
      out_channels = 2U;
      break;
    case 6:
      src_channels = 4U;
      out_mode = color_mode::rgb;
      out_channels = 4U;
      break;
    default:
      break;
  }

  const std::size_t sample_bytes = (depth_bits == 16U) ? 2U : 1U;
  const std::size_t bpp_bytes =
      static_cast<std::size_t>(src_channels) * sample_bytes;
  std::vector<std::uint8_t> decoded(static_cast<std::size_t>(width) *
                                        static_cast<std::size_t>(height) *
                                        bpp_bytes,
                                    0U);

  std::size_t raw_off = 0U;
  if (interlace == 0U) {
    const std::size_t row_bytes = static_cast<std::size_t>(width) * bpp_bytes;
    auto pass = unfilter_pass(raw, raw_off,
                              unfilter_spec{height, bpp_bytes, row_bytes});
    if (!pass.has_value()) {
      return qcore::result<image_document>::err(pass.error());
    }
    decoded = std::move(pass).take_value();
  } else {
    // Adam7 7-pass interlace layout.
    constexpr std::array<std::uint32_t, 7> kStartX = {0, 4, 0, 2, 0, 1, 0};
    constexpr std::array<std::uint32_t, 7> kStartY = {0, 0, 4, 0, 2, 0, 1};
    constexpr std::array<std::uint32_t, 7> kStepX = {8, 8, 4, 4, 2, 2, 1};
    constexpr std::array<std::uint32_t, 7> kStepY = {8, 8, 8, 4, 4, 2, 2};
    for (std::size_t p = 0; p < 7U; ++p) {
      if (width <= kStartX[p] || height <= kStartY[p]) {
        continue;
      }
      const std::uint32_t pw = (width - kStartX[p] + kStepX[p] - 1U) / kStepX[p];
      const std::uint32_t ph =
          (height - kStartY[p] + kStepY[p] - 1U) / kStepY[p];
      const std::size_t row_bytes = static_cast<std::size_t>(pw) * bpp_bytes;
      auto pass = unfilter_pass(raw, raw_off,
                                unfilter_spec{ph, bpp_bytes, row_bytes});
      if (!pass.has_value()) {
        return qcore::result<image_document>::err(pass.error());
      }
      const auto pass_bytes = std::move(pass).take_value();
      for (std::uint32_t py = 0; py < ph; ++py) {
        const std::uint32_t dy = kStartY[p] + py * kStepY[p];
        for (std::uint32_t px = 0; px < pw; ++px) {
          const std::uint32_t dx = kStartX[p] + px * kStepX[p];
          const std::size_t src_i =
              (static_cast<std::size_t>(py) * pw + px) * bpp_bytes;
          const std::size_t dst_i =
              (static_cast<std::size_t>(dy) * width + dx) * bpp_bytes;
          std::memcpy(decoded.data() + dst_i, pass_bytes.data() + src_i,
                      bpp_bytes);
        }
      }
    }
  }

  std::vector<std::uint8_t> final_pixels;
  if (color_type == 3U) {
    if (plte.size() < 3U || (plte.size() % 3U) != 0U) {
      return qcore::result<image_document>::err(qcore::make_error(
          errors::kBadFormat, "indexed PNG missing valid PLTE", "image"));
    }
    const std::size_t palette_entries = plte.size() / 3U;
    final_pixels.resize(static_cast<std::size_t>(width) *
                        static_cast<std::size_t>(height) * 4U);
    for (std::size_t i = 0; i < decoded.size(); ++i) {
      const std::size_t idx = decoded[i];
      if (idx >= palette_entries) {
        return qcore::result<image_document>::err(qcore::make_error(
            errors::kBadFormat, "PNG palette index out of range", "image"));
      }
      final_pixels[i * 4U + 0U] = plte[idx * 3U + 0U];
      final_pixels[i * 4U + 1U] = plte[idx * 3U + 1U];
      final_pixels[i * 4U + 2U] = plte[idx * 3U + 2U];
      final_pixels[i * 4U + 3U] = (idx < trns.size()) ? trns[idx] : 255U;
    }
  } else {
    final_pixels = std::move(decoded);
  }

  image_document doc;
  doc.width = width;
  doc.height = height;
  doc.mode = out_mode;
  doc.depth = (depth_bits == 16U) ? bit_depth::bits16 : bit_depth::bits8;
  doc.source_format = format_id::png;
  doc.icc_profile = std::move(icc_profile);
  doc.exif_data = std::move(exif_data);
  doc.preserved_blocks = std::move(preserved);

  layer base;
  base.id = 1;
  base.kind = layer_kind::raster;
  base.name = "Background";
  base.width = width;
  base.height = height;
  base.channel_count = out_channels;
  base.pixels = std::move(final_pixels);
  doc.layers.push_back(std::move(base));
  return qcore::result<image_document>::ok(std::move(doc));
}

qcore::result<std::vector<std::uint8_t>> encode_png(const image_document& doc) {
  auto valid = validate_document(doc);
  if (!valid.has_value()) {
    return qcore::result<std::vector<std::uint8_t>>::err(valid.error());
  }
  if (doc.depth != bit_depth::bits8 && doc.depth != bit_depth::bits16) {
    return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
        errors::kUnsupportedFeature, "PNG supports 8-bit and 16-bit only",
        "image"));
  }
  if (doc.layers.empty() || doc.layers[0].kind != layer_kind::raster ||
      doc.layers[0].pixels.empty()) {
    return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
        errors::kInvalidDocument, "PNG encode requires a raster layer",
        "image"));
  }
  const layer& src = doc.layers[0];
  std::uint8_t color_type = 6U;
  if (doc.mode == color_mode::grayscale) {
    color_type = (src.channel_count == 1U) ? 0U : 4U;
  } else if (doc.mode == color_mode::rgb) {
    color_type = (src.channel_count == 3U) ? 2U : 6U;
  } else {
    return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
        errors::kUnsupportedFeature,
        "PNG encode supports RGB and Grayscale only", "image"));
  }

  std::vector<std::uint8_t> out(kPngSignature.begin(), kPngSignature.end());
  std::vector<std::uint8_t> ihdr;
  ihdr.reserve(13U);
  write_be32(ihdr, doc.width);
  write_be32(ihdr, doc.height);
  ihdr.push_back(static_cast<std::uint8_t>(doc.depth));
  ihdr.push_back(color_type);
  ihdr.push_back(0U);  // deflate
  ihdr.push_back(0U);  // adaptive filtering
  ihdr.push_back(0U);  // non-interlaced
  append_chunk(out, {'I', 'H', 'D', 'R'}, ihdr);

  if (!doc.icc_profile.empty()) {
    auto z_icc = detail::zlib_compress(doc.icc_profile);
    if (!z_icc.has_value()) {
      return qcore::result<std::vector<std::uint8_t>>::err(z_icc.error());
    }
    std::vector<std::uint8_t> iccp;
    const std::string prof_name = "ICC";
    iccp.insert(iccp.end(), prof_name.begin(), prof_name.end());
    iccp.push_back(0U);
    iccp.push_back(0U);
    const auto comp = std::move(z_icc).take_value();
    iccp.insert(iccp.end(), comp.begin(), comp.end());
    append_chunk(out, {'i', 'C', 'C', 'P'}, iccp);
  }
  if (!doc.exif_data.empty()) {
    append_chunk(out, {'e', 'X', 'I', 'f'}, doc.exif_data);
  }
  for (const auto& blk : doc.preserved_blocks) {
    if (blk.scope == "png_chunk" && blk.tag.size() == 4U) {
      const std::array<std::uint8_t, 4> type = {
          static_cast<std::uint8_t>(blk.tag[0]),
          static_cast<std::uint8_t>(blk.tag[1]),
          static_cast<std::uint8_t>(blk.tag[2]),
          static_cast<std::uint8_t>(blk.tag[3])};
      append_chunk(out, type, blk.bytes);
    }
  }

  const std::size_t sample_bytes = bytes_per_sample(doc.depth);
  const std::size_t row_bytes =
      static_cast<std::size_t>(doc.width) *
      static_cast<std::size_t>(src.channel_count) * sample_bytes;
  std::vector<std::uint8_t> raw;
  raw.reserve(static_cast<std::size_t>(doc.height) * (1U + row_bytes));
  for (std::uint32_t y = 0; y < doc.height; ++y) {
    raw.push_back(0U);  // filter None
    const std::size_t row_off = static_cast<std::size_t>(y) * row_bytes;
    raw.insert(raw.end(),
               src.pixels.begin() + static_cast<std::ptrdiff_t>(row_off),
               src.pixels.begin() +
                   static_cast<std::ptrdiff_t>(row_off + row_bytes));
  }

  auto z_idat = detail::zlib_compress(raw);
  if (!z_idat.has_value()) {
    return qcore::result<std::vector<std::uint8_t>>::err(z_idat.error());
  }
  append_chunk(out, {'I', 'D', 'A', 'T'}, z_idat.value());
  append_chunk(out, {'I', 'E', 'N', 'D'}, {});
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
}

}  // namespace qcore::image
