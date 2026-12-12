// qcore::image::tiff — baseline (stripped & tiled) and Photoshop-layered
// TIFF (Image Source Data tag 37724) reader/writer (ORDER 56 Commit 5).
//
// Apache-2.0 ported/adapted into C++20 from pinned commit
// 45b6c8d9c2b6ed4ca9e5b832de90c2a93ebbd94a (see
// engine/qcore-image/third_party/LICENSE-APACHE, NOTICE, ATTRIBUTION.md).
// Modified for qcore::image::image_document.
#include "qcore/image/tiff.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>
#include <optional>
#include <span>

#include "detail/parse_number.hpp"
#include "detail/zlib_util.hpp"
#include "qcore/error.hpp"
#include "qcore/image/format_errors.hpp"
#include "qcore/image/psd.hpp"

namespace qcore::image {

namespace {

constexpr std::uint16_t kTagImageWidth = 256U;
constexpr std::uint16_t kTagImageLength = 257U;
constexpr std::uint16_t kTagBitsPerSample = 258U;
constexpr std::uint16_t kTagCompression = 259U;
constexpr std::uint16_t kTagPhotometric = 262U;
constexpr std::uint16_t kTagStripOffsets = 273U;
constexpr std::uint16_t kTagSamplesPerPixel = 277U;
constexpr std::uint16_t kTagRowsPerStrip = 278U;
constexpr std::uint16_t kTagStripByteCounts = 279U;
constexpr std::uint16_t kTagTileWidth = 322U;
constexpr std::uint16_t kTagTileLength = 323U;
constexpr std::uint16_t kTagTileOffsets = 324U;
constexpr std::uint16_t kTagTileByteCounts = 325U;
constexpr std::uint16_t kTagExtraSamples = 338U;
constexpr std::uint16_t kTagPredictor = 317U;
constexpr std::uint16_t kTagSampleFormat = 339U;
constexpr std::uint16_t kTagIccProfile = 34675U;
constexpr std::uint16_t kTagPhotoshopLayers = 37724U;

constexpr char kPsdLayerBlockHeader[] = "Adobe Photoshop Document Data Block";
constexpr std::size_t kPsdLayerBlockHeaderLen = 36U;  // includes NUL

std::uint16_t rd16(const std::uint8_t* p, bool le) {
  if (le) {
    return static_cast<std::uint16_t>(p[0] |
                                      (static_cast<std::uint16_t>(p[1]) << 8U));
  }
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8U) |
                                    p[1]);
}

std::uint32_t rd32(const std::uint8_t* p, bool le) {
  if (le) {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8U) |
           (static_cast<std::uint32_t>(p[2]) << 16U) |
           (static_cast<std::uint32_t>(p[3]) << 24U);
  }
  return (static_cast<std::uint32_t>(p[0]) << 24U) |
         (static_cast<std::uint32_t>(p[1]) << 16U) |
         (static_cast<std::uint32_t>(p[2]) << 8U) |
         static_cast<std::uint32_t>(p[3]);
}

// 16-bit samples are held big-endian in an image_document: that is what PNG
// and PSD carry, and what their readers and writers copy verbatim. This writer
// declares 'II' (little-endian), so a 16-bit sample has to be swapped on the
// way out and back on the way in - otherwise the file states one order and
// holds the other, and every conforming reader sees a byte-swapped pixel.
void swap16_in_place(std::vector<std::uint8_t>& bytes) {
  for (std::size_t i = 0; i + 1U < bytes.size(); i += 2U) {
    std::swap(bytes[i], bytes[i + 1U]);
  }
}

void wr_le16(std::vector<std::uint8_t>& out, std::uint16_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
}

void wr_le32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
}

void wr_be32(std::vector<std::uint8_t>& out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>((v >> 24U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 16U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
}

std::size_t tiff_type_size(std::uint16_t type) {
  switch (type) {
    case 1:
    case 2:
    case 6:
    case 7:
      return 1U;
    case 3:
    case 8:
      return 2U;
    case 4:
    case 9:
    case 11:
      return 4U;
    case 5:
    case 10:
    case 12:
      return 8U;
    default:
      return 1U;
  }
}

struct tiff_array_desc {
  std::uint16_t type = 0;
  std::uint32_t count = 0;
  std::uint32_t val_or_off = 0;
  bool le = true;
};

std::vector<std::uint32_t> read_u32_array(std::span<const std::uint8_t> bytes,
                                          tiff_array_desc d) {
  std::vector<std::uint32_t> out;
  const std::size_t esz = tiff_type_size(d.type);
  if (d.count == 1U && esz <= 4U) {
    if (d.type == 3U) {
      out.push_back(d.le ? (d.val_or_off & 0xFFFFU)
                         : ((d.val_or_off >> 16U) & 0xFFFFU));
    } else {
      out.push_back(d.val_or_off);
    }
    return out;
  }
  const std::size_t total = static_cast<std::size_t>(d.count) * esz;
  if (static_cast<std::size_t>(d.val_or_off) + total > bytes.size()) {
    return out;
  }
  out.reserve(d.count);
  for (std::uint32_t i = 0; i < d.count; ++i) {
    const std::uint8_t* p =
        bytes.data() + static_cast<std::size_t>(d.val_or_off) +
        static_cast<std::size_t>(i) * esz;
    if (d.type == 3U) {
      out.push_back(rd16(p, d.le));
    } else if (d.type == 4U) {
      out.push_back(rd32(p, d.le));
    } else {
      out.push_back(p[0]);
    }
  }
  return out;
}

struct ifd_write_entry {
  std::uint16_t tag = 0;
  std::uint16_t type = 0;
  std::uint32_t count = 0;
  std::vector<std::uint8_t> raw_bytes;
};

qcore::result<std::vector<std::uint8_t>> lzw_decompress(std::span<const std::uint8_t> input,
                                                        std::size_t max_output) {
  constexpr std::uint32_t kClearCode = 256U;
  constexpr std::uint32_t kEoiCode = 257U;
  constexpr std::uint32_t kFirstFree = 258U;
  constexpr std::uint32_t kMaxCodes = 4096U;
  // Heap, not stack: two 4096-entry tables are 20 KB of frame, which MSVC
  // /analyze rejects (C6262). A vector per call keeps the decoder free of
  // shared mutable state, so it stays safe to run on several threads.
  std::vector<std::int32_t> prefix(kMaxCodes, 0);
  std::vector<std::uint8_t> suffix(kMaxCodes, 0);
  const auto reset_table = [&]() {
    for (std::uint32_t i = 0; i < 256U; ++i) {
      prefix[i] = -1;
      suffix[i] = static_cast<std::uint8_t>(i);
    }
  };
  reset_table();
  std::vector<std::uint8_t> output;
  std::vector<std::uint8_t> prev;
  std::vector<std::uint8_t> entry;
  std::uint32_t next_code = kFirstFree;
  std::uint32_t prev_code = 0U;
  int width = 9;
  bool have_prev = false;
  std::size_t bit_pos = 0;
  const std::size_t total_bits = input.size() * 8U;
  while (bit_pos + static_cast<std::size_t>(width) <= total_bits) {
    std::uint32_t code = 0U;
    for (int i = 0; i < width; ++i) {
      const std::size_t p = bit_pos + static_cast<std::size_t>(i);
      code = (code << 1U) | ((input[p >> 3U] >> (7U - (p & 7U))) & 1U);
    }
    bit_pos += static_cast<std::size_t>(width);
    if (code == kClearCode) {
      reset_table();
      next_code = kFirstFree;
      width = 9;
      have_prev = false;
      prev.clear();
      continue;
    }
    if (code == kEoiCode) {
      break;
    }
    entry.clear();
    if (code < next_code) {
      std::uint32_t walk = code;
      while (walk >= 256U) {
        entry.push_back(suffix[walk]);
        walk = static_cast<std::uint32_t>(prefix[walk]);
      }
      entry.push_back(static_cast<std::uint8_t>(walk));
      std::reverse(entry.begin(), entry.end());
    } else if (code == next_code && have_prev) {
      entry = prev;
      entry.push_back(prev.front());
    } else {
      return qcore::result<std::vector<std::uint8_t>>::err(
          qcore::make_error(errors::kBadFormat, "TIFF LZW code out of range", "image"));
    }
    output.insert(output.end(), entry.begin(), entry.end());
    if (output.size() > max_output) {
      return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
          errors::kLimitExceeded, "TIFF LZW output exceeds the strip size", "image"));
    }
    if (have_prev && next_code < kMaxCodes) {
      prefix[next_code] = static_cast<std::int32_t>(prev_code);
      suffix[next_code] = entry.front();
      ++next_code;
      if (next_code == (1U << static_cast<std::uint32_t>(width)) - 1U && width < 12) {
        ++width;  // TIFF LZW early change: widen one entry before the table fills.
      }
    }
    prev = entry;
    prev_code = code;
    have_prev = true;
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(output));
}

// The two TIFF codec parameters that decide whether a predictor applies.
struct predictor_codec {
  std::uint16_t predictor = 1;
  std::uint16_t compression = 1;
};

// Row geometry of the tile being de-predicted.
struct predictor_geometry {
  std::size_t row_samples = 0;
  std::uint32_t spp = 1;
  std::size_t rows = 0;
  std::uint32_t bps = 1;
  std::uint16_t sample_format = 1;
};

std::optional<qcore::error> apply_predictor(std::span<std::uint8_t> chunk,
                                            predictor_geometry geometry, bool le,
                                            predictor_codec codec) {
  const std::size_t row_samples = geometry.row_samples;
  const std::uint32_t spp = geometry.spp;
  const std::size_t rows = geometry.rows;
  const std::uint32_t bps = geometry.bps;
  const std::uint16_t sample_format = geometry.sample_format;
  const std::uint16_t predictor = codec.predictor;
  const std::uint16_t compression = codec.compression;
  if (predictor == 1U) {
    return std::nullopt;
  }
  if (compression != 5U && compression != 8U && compression != 32946U) {
    // libtiff wires the predictor only into the LZW and Deflate codecs.
    return std::nullopt;
  }
  std::uint16_t effective = predictor;
  if (predictor == 2U && sample_format == 3U) {
    effective = 3U;  // libtiff maps predictor 2 on float samples to the FP predictor.
  }
  const std::size_t sample_bytes = bps / 8U;
  if (spp == 0U || sample_bytes == 0U || row_samples == 0U) {
    return std::nullopt;
  }
  const std::size_t row_bytes = row_samples * sample_bytes;
  if (chunk.size() < row_bytes * rows) {
    return std::nullopt;  // The caller reports the truncation.
  }
  if (effective == 2U) {
    if (bps != 8U && bps != 16U && bps != 32U) {
      return qcore::make_error(errors::kUnsupportedFeature, "unsupported TIFF predictor sample size", "image");
    }
    for (std::size_t row = 0; row < rows; ++row) {
      std::uint8_t* const line = chunk.data() + row * row_bytes;
      if (bps == 8U) {
        for (std::size_t i = spp; i < row_samples; ++i) {
          line[i] = static_cast<std::uint8_t>(line[i] + line[i - spp]);
        }
      } else if (bps == 16U) {
        for (std::size_t i = spp; i < row_samples; ++i) {
          const std::uint32_t value = (rd16(line + i * 2U, le) + rd16(line + (i - spp) * 2U, le)) & 0xffffU;
          if (le) {
            line[i * 2U] = static_cast<std::uint8_t>(value & 0xffU);
            line[i * 2U + 1U] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
          } else {
            line[i * 2U] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
            line[i * 2U + 1U] = static_cast<std::uint8_t>(value & 0xffU);
          }
        }
      } else {
        for (std::size_t i = spp; i < row_samples; ++i) {
          const std::uint32_t value = rd32(line + i * 4U, le) + rd32(line + (i - spp) * 4U, le);
          if (le) {
            line[i * 4U] = static_cast<std::uint8_t>(value & 0xffU);
            line[i * 4U + 1U] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
            line[i * 4U + 2U] = static_cast<std::uint8_t>((value >> 16U) & 0xffU);
            line[i * 4U + 3U] = static_cast<std::uint8_t>((value >> 24U) & 0xffU);
          } else {
            line[i * 4U] = static_cast<std::uint8_t>((value >> 24U) & 0xffU);
            line[i * 4U + 1U] = static_cast<std::uint8_t>((value >> 16U) & 0xffU);
            line[i * 4U + 2U] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
            line[i * 4U + 3U] = static_cast<std::uint8_t>(value & 0xffU);
          }
        }
      }
    }
    return std::nullopt;
  }
  if (effective == 3U) {
    if (sample_format != 3U || bps != 32U) {
      return qcore::make_error(errors::kUnsupportedFeature, "TIFF floating-point predictor needs 32-bit float samples", "image");
    }
    std::vector<std::uint8_t> planes(row_bytes);
    const std::size_t stride = static_cast<std::size_t>(spp) * 4U;
    for (std::size_t row = 0; row < rows; ++row) {
      std::uint8_t* const line = chunk.data() + row * row_bytes;
      for (std::size_t i = stride; i < row_bytes; ++i) {
        line[i] = static_cast<std::uint8_t>(line[i] + line[i - stride]);
      }
      std::memcpy(planes.data(), line, row_bytes);
      for (std::size_t sample = 0; sample < row_samples; ++sample) {
        for (std::size_t byte = 0; byte < 4U; ++byte) {
          line[sample * 4U + byte] = planes[byte * row_samples + sample];
        }
      }
    }
    return std::nullopt;
  }
  return qcore::make_error(errors::kUnsupportedFeature, "unsupported TIFF predictor", "image");
}


}  // namespace

qcore::result<image_document> decode_tiff(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < 8U) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "truncated TIFF header", "image"));
  }
  bool le = false;
  if (bytes[0] == 'I' && bytes[1] == 'I') {
    le = true;
  } else if (bytes[0] == 'M' && bytes[1] == 'M') {
    le = false;
  } else {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "invalid TIFF byte-order mark", "image"));
  }
  if (rd16(bytes.data() + 2U, le) != 42U) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "invalid TIFF magic number", "image"));
  }
  const std::uint32_t ifd_off = rd32(bytes.data() + 4U, le);
  if (static_cast<std::size_t>(ifd_off) + 2U > bytes.size()) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "TIFF IFD offset out of range", "image"));
  }
  const std::uint16_t entry_count = rd16(bytes.data() + ifd_off, le);
  if (static_cast<std::size_t>(ifd_off) + 2U +
          static_cast<std::size_t>(entry_count) * 12U >
      bytes.size()) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "truncated TIFF IFD entries", "image"));
  }

  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint16_t bps = 8U;
  std::uint16_t compression = 1U;
  std::uint16_t photometric = 2U;
  std::uint16_t spp = 1U;  // TIFF default when tag 277 is absent.
  std::uint16_t predictor = 1U;
  std::uint16_t sample_format = 1U;
  std::uint32_t rows_per_strip = 0;
  std::uint32_t tile_w = 0;
  std::uint32_t tile_h = 0;
  std::vector<std::uint32_t> strip_offsets;
  std::vector<std::uint32_t> strip_counts;
  std::vector<std::uint32_t> tile_offsets;
  std::vector<std::uint32_t> tile_counts;
  std::vector<std::uint8_t> icc_profile;
  std::vector<std::uint8_t> ps_layer_tag;
  std::vector<preserved_block> preserved;

  for (std::uint16_t i = 0; i < entry_count; ++i) {
    const std::size_t epos =
        static_cast<std::size_t>(ifd_off) + 2U + static_cast<std::size_t>(i) * 12U;
    const std::uint16_t tag = rd16(bytes.data() + epos, le);
    const std::uint16_t type = rd16(bytes.data() + epos + 2U, le);
    const std::uint32_t count = rd32(bytes.data() + epos + 4U, le);
    const std::uint32_t val_off = rd32(bytes.data() + epos + 8U, le);

    const auto vals =
        read_u32_array(bytes, tiff_array_desc{type, count, val_off, le});
    const auto raw_tag_bytes = [&]() -> std::vector<std::uint8_t> {
      const std::size_t n = static_cast<std::size_t>(count) * tiff_type_size(type);
      if (n <= 4U) {
        return std::vector<std::uint8_t>(
            bytes.begin() + static_cast<std::ptrdiff_t>(epos + 8U),
            bytes.begin() + static_cast<std::ptrdiff_t>(epos + 8U + n));
      }
      if (static_cast<std::size_t>(val_off) + n <= bytes.size()) {
        return std::vector<std::uint8_t>(
            bytes.begin() + static_cast<std::ptrdiff_t>(val_off),
            bytes.begin() + static_cast<std::ptrdiff_t>(val_off + n));
      }
      return {};
    };

    switch (tag) {
      case kTagPredictor:
        if (!vals.empty()) predictor = static_cast<std::uint16_t>(vals[0]);
        break;
      case kTagSampleFormat:
        if (!vals.empty()) sample_format = static_cast<std::uint16_t>(vals[0]);
        break;
      case kTagImageWidth:
        if (!vals.empty()) width = vals[0];
        break;
      case kTagImageLength:
        if (!vals.empty()) height = vals[0];
        break;
      case kTagBitsPerSample:
        if (!vals.empty()) bps = static_cast<std::uint16_t>(vals[0]);
        break;
      case kTagCompression:
        if (!vals.empty()) compression = static_cast<std::uint16_t>(vals[0]);
        break;
      case kTagPhotometric:
        if (!vals.empty()) photometric = static_cast<std::uint16_t>(vals[0]);
        break;
      case kTagSamplesPerPixel:
        if (!vals.empty()) spp = static_cast<std::uint16_t>(vals[0]);
        break;
      case kTagRowsPerStrip:
        if (!vals.empty()) rows_per_strip = vals[0];
        break;
      case kTagStripOffsets:
        strip_offsets = vals;
        break;
      case kTagStripByteCounts:
        strip_counts = vals;
        break;
      case kTagTileWidth:
        if (!vals.empty()) tile_w = vals[0];
        break;
      case kTagTileLength:
        if (!vals.empty()) tile_h = vals[0];
        break;
      case kTagTileOffsets:
        tile_offsets = vals;
        break;
      case kTagTileByteCounts:
        tile_counts = vals;
        break;
      case kTagExtraSamples:
        break;
      case kTagIccProfile:
        icc_profile = raw_tag_bytes();
        break;
      case kTagPhotoshopLayers:
        ps_layer_tag = raw_tag_bytes();
        break;
      default:
        preserved.push_back(
            preserved_block{std::to_string(tag), "tiff_tag", raw_tag_bytes()});
        break;
    }
  }

  if (width == 0U || height == 0U || (bps != 8U && bps != 16U && bps != 32U)) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "invalid TIFF dimensions or bit depth", "image"));
  }
  color_mode mode = color_mode::rgb;
  if (photometric == 0U || photometric == 1U) {
    mode = color_mode::grayscale;
  } else if (photometric == 5U) {
    mode = color_mode::cmyk;
  } else if (photometric == 8U || photometric == 9U) {
    mode = color_mode::lab;
  }
  const auto depth = static_cast<bit_depth>(bps);
  const std::size_t sample_bytes = bytes_per_sample(depth);

  image_document doc;
  doc.width = width;
  doc.height = height;
  doc.mode = mode;
  doc.depth = depth;
  doc.source_format = format_id::tiff;
  doc.icc_profile = std::move(icc_profile);
  doc.preserved_blocks = std::move(preserved);

  // If Photoshop Image Source Data tag (37724) is present, decode layers!
  if (ps_layer_tag.size() > kPsdLayerBlockHeaderLen + 12U &&
      std::memcmp(ps_layer_tag.data(), kPsdLayerBlockHeader,
                  kPsdLayerBlockHeaderLen) == 0) {
    std::size_t p = kPsdLayerBlockHeaderLen;
    while (p + 12U <= ps_layer_tag.size()) {
      if (std::memcmp(ps_layer_tag.data() + p, "8BIM", 4U) != 0) {
        break;
      }
      const std::string key(
          reinterpret_cast<const char*>(ps_layer_tag.data() + p + 4U), 4U);
      const std::uint32_t blen = rd32(ps_layer_tag.data() + p + 8U, false);
      p += 12U;
      if (p + blen > ps_layer_tag.size()) {
        break;
      }
      const auto slice =
          std::span<const std::uint8_t>(ps_layer_tag.data() + p, blen);
      p += blen + ((blen & 3U) != 0U ? (4U - (blen & 3U)) : 0U);
      if (key == "Layr" || key == "Lr16" || key == "Lr32") {
        auto lres = decode_psd_layer_block(slice, false, depth, mode);
        if (!lres.has_value()) {
          return qcore::result<image_document>::err(lres.error());
        }
        doc.layers = std::move(lres).take_value();
      } else {
        doc.add_preserved_block(preserved_block{
            key, "tiff_psd_block",
            std::vector<std::uint8_t>(slice.begin(), slice.end())});
      }
    }
  }

  // If no Photoshop layers were present, decode baseline stripped/tiled pixels.
  if (doc.layers.empty()) {
    const std::size_t bpp = static_cast<std::size_t>(spp) * sample_bytes;
    // A strip or tile can never decompress to more than the whole image, so
    // this is the ceiling handed to the LZW decoder. Without it a few KB of
    // LZW can expand without limit.
    const std::size_t image_bytes = static_cast<std::size_t>(width) * height * bpp;
    std::vector<std::uint8_t> pixels(image_bytes, 0U);
    const auto decompress_chunk =
        [&](std::uint32_t off,
            std::uint32_t cnt) -> qcore::result<std::vector<std::uint8_t>> {
      if (static_cast<std::size_t>(off) + cnt > bytes.size()) {
        return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
            errors::kBadFormat, "TIFF strip/tile out of bounds", "image"));
      }
      const auto slice = bytes.subspan(off, cnt);
      if (compression == 1U) {
        return qcore::result<std::vector<std::uint8_t>>::ok(
            std::vector<std::uint8_t>(slice.begin(), slice.end()));
      }
      if (compression == 8U || compression == 32946U) {
        return detail::zlib_decompress(slice);
      }
      if (compression == 5U) {
        return lzw_decompress(slice, image_bytes);
      }
      return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
          errors::kUnsupportedFeature, "unsupported TIFF compression", "image"));
    };

    if (tile_w > 0U && tile_h > 0U && !tile_offsets.empty()) {
      const std::uint32_t tx_cnt = (width + tile_w - 1U) / tile_w;
      const std::uint32_t ty_cnt = (height + tile_h - 1U) / tile_h;
      for (std::uint32_t ty = 0; ty < ty_cnt; ++ty) {
        for (std::uint32_t tx = 0; tx < tx_cnt; ++tx) {
          const std::size_t ti =
              static_cast<std::size_t>(ty) * tx_cnt + tx;
          if (ti >= tile_offsets.size() || ti >= tile_counts.size()) {
            break;
          }
          auto chunk = decompress_chunk(tile_offsets[ti], tile_counts[ti]);
          if (!chunk.has_value()) {
            return qcore::result<image_document>::err(chunk.error());
          }
          auto tdata = std::move(chunk).take_value();
        const std::size_t tile_row_bytes = static_cast<std::size_t>(tile_w) * bpp;
        const std::size_t tile_rows = tile_row_bytes == 0U ? 0U : std::min<std::size_t>(tile_h, tdata.size() / tile_row_bytes);
        if (auto perr = apply_predictor(std::span<std::uint8_t>(tdata.data(), tile_rows * tile_row_bytes),
                     {static_cast<std::size_t>(tile_w) * spp, spp, tile_rows, bps, sample_format}, le,
                     {predictor, compression}); perr.has_value()) {
          return qcore::result<image_document>::err(*perr);
        }
          for (std::uint32_t py = 0; py < tile_h; ++py) {
            const std::uint32_t dy = ty * tile_h + py;
            if (dy >= height) {
              break;
            }
            const std::uint32_t copy_w =
                std::min<std::uint32_t>(tile_w, width - tx * tile_w);
            const std::size_t src_off =
                static_cast<std::size_t>(py) * tile_w * bpp;
            const std::size_t dst_off =
                (static_cast<std::size_t>(dy) * width +
                 static_cast<std::size_t>(tx) * tile_w) *
                bpp;
            if (src_off + copy_w * bpp <= tdata.size()) {
              std::memcpy(pixels.data() + dst_off, tdata.data() + src_off,
                          copy_w * bpp);
            }
          }
        }
      }
    } else if (!strip_offsets.empty()) {
      if (rows_per_strip == 0U) {
        rows_per_strip = height;
      }
      std::uint32_t cur_y = 0;
      for (std::size_t si = 0;
           si < strip_offsets.size() && si < strip_counts.size() &&
           cur_y < height;
           ++si) {
        auto chunk = decompress_chunk(strip_offsets[si], strip_counts[si]);
        if (!chunk.has_value()) {
          return qcore::result<image_document>::err(chunk.error());
        }
        auto sdata = std::move(chunk).take_value();
        const std::uint32_t rows =
            std::min<std::uint32_t>(rows_per_strip, height - cur_y);
        const std::size_t copy_bytes =
            std::min<std::size_t>(sdata.size(),
                                  static_cast<std::size_t>(rows) * width * bpp);
    const std::size_t row_bytes = static_cast<std::size_t>(width) * bpp;
    const std::size_t full_rows = row_bytes == 0U ? 0U : copy_bytes / row_bytes;
    if (auto perr = apply_predictor(std::span<std::uint8_t>(sdata.data(), full_rows * row_bytes),
                     {static_cast<std::size_t>(width) * spp, spp, full_rows, bps, sample_format}, le,
                     {predictor, compression}); perr.has_value()) {
      return qcore::result<image_document>::err(*perr);
    }
        std::memcpy(pixels.data() + static_cast<std::size_t>(cur_y) * width * bpp,
                    sdata.data(), copy_bytes);
        cur_y += rows;
      }
    }

    // A little-endian file holds little-endian 16-bit samples; the document
    // holds them big-endian, the order PNG and PSD carry.
    if (depth == bit_depth::bits16 && le) {
      swap16_in_place(pixels);
    }

    layer base;
    base.id = 1;
    base.kind = layer_kind::raster;
    base.name = "Background";
    base.width = width;
    base.height = height;
    base.channel_count = spp;
    base.pixels = std::move(pixels);
    doc.layers.push_back(std::move(base));
  }

  return qcore::result<image_document>::ok(std::move(doc));
}

qcore::result<std::vector<std::uint8_t>> encode_tiff(
    const image_document& doc,
    tiff_encode_options options) {
  auto valid = validate_document(doc);
  if (!valid.has_value()) {
    return qcore::result<std::vector<std::uint8_t>>::err(valid.error());
  }
  const std::uint32_t base_ch = base_channel_count(doc.mode);
  const bool has_alpha =
      !doc.layers.empty() && doc.layers[0].channel_count > base_ch;
  const std::uint16_t spp = static_cast<std::uint16_t>(base_ch + (has_alpha ? 1U : 0U));
  const std::size_t sample_bytes = bytes_per_sample(doc.depth);
  const std::size_t bpp = static_cast<std::size_t>(spp) * sample_bytes;

  // Composite/base pixel buffer
  std::vector<std::uint8_t> flat(
      static_cast<std::size_t>(doc.width) * doc.height * bpp, 0U);
  if (!doc.layers.empty() && doc.layers[0].kind == layer_kind::raster &&
      doc.layers[0].pixels.size() == flat.size()) {
    flat = doc.layers[0].pixels;
  }

  // The declared order is little-endian (the header below), so the big-endian
  // document samples go out little-endian.
  if (doc.depth == bit_depth::bits16) {
    swap16_in_place(flat);
  }

  std::vector<std::uint8_t> out;
  // Little-endian TIFF header
  out.push_back('I');
  out.push_back('I');
  wr_le16(out, 42U);
  wr_le32(out, 0U);  // placeholder IFD offset

  const auto write_chunk = [&](std::span<const std::uint8_t> raw)
      -> qcore::result<std::pair<std::uint32_t, std::uint32_t>> {
    const auto off = static_cast<std::uint32_t>(out.size());
    if (options.compress_deflate) {
      auto z = detail::zlib_compress(raw);
      if (!z.has_value()) {
        return qcore::result<std::pair<std::uint32_t, std::uint32_t>>::err(
            z.error());
      }
      const auto comp = std::move(z).take_value();
      out.insert(out.end(), comp.begin(), comp.end());
      return qcore::result<std::pair<std::uint32_t, std::uint32_t>>::ok(
          {off, static_cast<std::uint32_t>(comp.size())});
    }
    out.insert(out.end(), raw.begin(), raw.end());
    return qcore::result<std::pair<std::uint32_t, std::uint32_t>>::ok(
        {off, static_cast<std::uint32_t>(raw.size())});
  };

  std::vector<std::uint32_t> offsets;
  std::vector<std::uint32_t> counts;
  const std::uint32_t tsz = std::max<std::uint32_t>(1U, options.tile_size);
  if (options.tiled) {
    const std::uint32_t tx_cnt = (doc.width + tsz - 1U) / tsz;
    const std::uint32_t ty_cnt = (doc.height + tsz - 1U) / tsz;
    for (std::uint32_t ty = 0; ty < ty_cnt; ++ty) {
      for (std::uint32_t tx = 0; tx < tx_cnt; ++tx) {
        std::vector<std::uint8_t> tile(
            static_cast<std::size_t>(tsz) * tsz * bpp, 0U);
        for (std::uint32_t py = 0; py < tsz; ++py) {
          const std::uint32_t dy = ty * tsz + py;
          if (dy >= doc.height) {
            break;
          }
          const std::uint32_t cw =
              std::min<std::uint32_t>(tsz, doc.width - tx * tsz);
          std::memcpy(tile.data() + static_cast<std::size_t>(py) * tsz * bpp,
                      flat.data() +
                          (static_cast<std::size_t>(dy) * doc.width +
                           static_cast<std::size_t>(tx) * tsz) *
                              bpp,
                      cw * bpp);
        }
        auto wr = write_chunk(tile);
        if (!wr.has_value()) {
          return qcore::result<std::vector<std::uint8_t>>::err(wr.error());
        }
        offsets.push_back(wr.value().first);
        counts.push_back(wr.value().second);
      }
    }
  } else {
    auto wr = write_chunk(flat);
    if (!wr.has_value()) {
      return qcore::result<std::vector<std::uint8_t>>::err(wr.error());
    }
    offsets.push_back(wr.value().first);
    counts.push_back(wr.value().second);
  }

  std::vector<ifd_write_entry> entries;
  const auto add_u32 = [&](std::uint16_t tag, std::uint32_t v) {
    std::vector<std::uint8_t> b;
    wr_le32(b, v);
    entries.push_back(ifd_write_entry{tag, 4U, 1U, std::move(b)});
  };
  const auto add_u16 = [&](std::uint16_t tag, std::uint16_t v) {
    std::vector<std::uint8_t> b;
    wr_le16(b, v);
    entries.push_back(ifd_write_entry{tag, 3U, 1U, std::move(b)});
  };
  const auto add_u32_vec = [&](std::uint16_t tag,
                               const std::vector<std::uint32_t>& vs) {
    std::vector<std::uint8_t> b;
    for (const auto v : vs) {
      wr_le32(b, v);
    }
    entries.push_back(ifd_write_entry{tag, 4U, static_cast<std::uint32_t>(vs.size()),
                                      std::move(b)});
  };

  add_u32(kTagImageWidth, doc.width);
  add_u32(kTagImageLength, doc.height);
  {
    std::vector<std::uint8_t> b;
    for (std::uint16_t i = 0; i < spp; ++i) {
      wr_le16(b, static_cast<std::uint16_t>(doc.depth));
    }
    entries.push_back(ifd_write_entry{kTagBitsPerSample, 3U, spp, std::move(b)});
  }
  add_u16(kTagCompression, options.compress_deflate ? 8U : 1U);
  std::uint16_t photo = 2U;
  if (doc.mode == color_mode::grayscale) photo = 1U;
  if (doc.mode == color_mode::cmyk) photo = 5U;
  if (doc.mode == color_mode::lab) photo = 8U;
  add_u16(kTagPhotometric, photo);
  add_u16(kTagSamplesPerPixel, spp);
  if (options.tiled) {
    add_u32(kTagTileWidth, tsz);
    add_u32(kTagTileLength, tsz);
    add_u32_vec(kTagTileOffsets, offsets);
    add_u32_vec(kTagTileByteCounts, counts);
  } else {
    add_u32_vec(kTagStripOffsets, offsets);
    add_u32(kTagRowsPerStrip, doc.height);
    add_u32_vec(kTagStripByteCounts, counts);
  }
  if (has_alpha) {
    add_u16(kTagExtraSamples, 2U);
  }
  if (!doc.icc_profile.empty()) {
    entries.push_back(ifd_write_entry{
        kTagIccProfile, 7U, static_cast<std::uint32_t>(doc.icc_profile.size()),
        doc.icc_profile});
  }

  // Embed Photoshop Image Source Data (tag 37724) whenever multiple layers or
  // rich layer metadata exist.
  if (!doc.layers.empty()) {
    auto lblock =
        encode_psd_layer_block(doc.layers, false, doc.depth, doc.mode);
    if (!lblock.has_value()) {
      return qcore::result<std::vector<std::uint8_t>>::err(lblock.error());
    }
    std::vector<std::uint8_t> tag37724(
        reinterpret_cast<const std::uint8_t*>(kPsdLayerBlockHeader),
        reinterpret_cast<const std::uint8_t*>(kPsdLayerBlockHeader) +
            kPsdLayerBlockHeaderLen);
    const std::string lkey = (doc.depth == bit_depth::bits32)
                                 ? "Lr32"
                                 : ((doc.depth == bit_depth::bits16) ? "Lr16"
                                                                     : "Layr");
    tag37724.insert(tag37724.end(), {'8', 'B', 'I', 'M'});
    tag37724.insert(tag37724.end(), lkey.begin(), lkey.end());
    const auto lb = std::move(lblock).take_value();
    wr_be32(tag37724, static_cast<std::uint32_t>(lb.size()));
    tag37724.insert(tag37724.end(), lb.begin(), lb.end());
    while ((tag37724.size() & 3U) != 0U) {
      tag37724.push_back(0U);
    }
    for (const auto& blk : doc.preserved_blocks) {
      if (blk.scope == "tiff_psd_block" && blk.tag.size() == 4U) {
        tag37724.insert(tag37724.end(), {'8', 'B', 'I', 'M'});
        tag37724.insert(tag37724.end(), blk.tag.begin(), blk.tag.end());
        wr_be32(tag37724, static_cast<std::uint32_t>(blk.bytes.size()));
        tag37724.insert(tag37724.end(), blk.bytes.begin(), blk.bytes.end());
        while ((tag37724.size() & 3U) != 0U) {
          tag37724.push_back(0U);
        }
      }
    }
    entries.push_back(ifd_write_entry{
        kTagPhotoshopLayers, 7U, static_cast<std::uint32_t>(tag37724.size()),
        std::move(tag37724)});
  }

  for (const auto& blk : doc.preserved_blocks) {
    if (blk.scope == "tiff_tag") {
      const auto tid = detail::parse_integer<std::uint16_t>(blk.tag);
      if (!tid.has_value()) {
        return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
            errors::kBadFormat, "preserved TIFF tag id is not a number", "image"));
      }
      entries.push_back(ifd_write_entry{
          tid.value(), 7U, static_cast<std::uint32_t>(blk.bytes.size()),
          blk.bytes});
    }
  }

  std::sort(entries.begin(), entries.end(),
            [](const auto& a, const auto& b) { return a.tag < b.tag; });

  // Write out-of-line tag payloads first.
  std::vector<std::uint32_t> payload_offsets(entries.size(), 0U);
  for (std::size_t i = 0; i < entries.size(); ++i) {
    if (entries[i].raw_bytes.size() > 4U) {
      if ((out.size() & 1U) != 0U) {
        out.push_back(0U);
      }
      payload_offsets[i] = static_cast<std::uint32_t>(out.size());
      out.insert(out.end(), entries[i].raw_bytes.begin(),
                 entries[i].raw_bytes.end());
    }
  }
  if ((out.size() & 1U) != 0U) {
    out.push_back(0U);
  }
  const auto ifd_offset = static_cast<std::uint32_t>(out.size());
  out[4] = static_cast<std::uint8_t>(ifd_offset & 0xFFU);
  out[5] = static_cast<std::uint8_t>((ifd_offset >> 8U) & 0xFFU);
  out[6] = static_cast<std::uint8_t>((ifd_offset >> 16U) & 0xFFU);
  out[7] = static_cast<std::uint8_t>((ifd_offset >> 24U) & 0xFFU);

  wr_le16(out, static_cast<std::uint16_t>(entries.size()));
  for (std::size_t i = 0; i < entries.size(); ++i) {
    wr_le16(out, entries[i].tag);
    wr_le16(out, entries[i].type);
    wr_le32(out, entries[i].count);
    if (entries[i].raw_bytes.size() <= 4U) {
      std::array<std::uint8_t, 4> inline_val{};
      std::memcpy(inline_val.data(), entries[i].raw_bytes.data(),
                  entries[i].raw_bytes.size());
      out.insert(out.end(), inline_val.begin(), inline_val.end());
    } else {
      wr_le32(out, payload_offsets[i]);
    }
  }
  wr_le32(out, 0U);  // next IFD = 0
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
}

}  // namespace qcore::image
