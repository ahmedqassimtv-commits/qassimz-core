// qcore::image::identify implementation (ORDER 56 Commit 10).
#include "qcore/image/identify.hpp"

#include "webp.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

#include "qcore/error.hpp"
#include "qcore/image/format_errors.hpp"
#include "qcore/image/jpeg.hpp"
#include "qcore/image/kra_xcf.hpp"
#include "qcore/image/ora_pdn.hpp"
#include "qcore/image/pdf.hpp"
#include "qcore/image/png.hpp"
#include "qcore/image/psd.hpp"
#include "qcore/image/svg.hpp"
#include "qcore/image/tiff.hpp"

namespace qcore::image {

namespace {

constexpr std::size_t kMaxIdentifyBytes = 65536U;

constexpr std::array<std::uint8_t, 8> kPngSig = {
    0x89U, 0x50U, 0x4EU, 0x47U, 0x0DU, 0x0AU, 0x1AU, 0x0AU};

constexpr std::array<std::uint8_t, 16> kInddSig = {
    0x06U, 0x06U, 0xEDU, 0xF5U, 0xD8U, 0x1DU, 0x46U, 0xE5U,
    0xBDU, 0x31U, 0xEFU, 0xE7U, 0xFEU, 0x74U, 0xB7U, 0x1DU};

bool contains_ascii(std::span<const std::uint8_t> buf, std::string_view needle) {
  if (needle.empty() || buf.size() < needle.size()) {
    return false;
  }
  const std::string_view hay(reinterpret_cast<const char*>(buf.data()),
                             buf.size());
  return hay.find(needle) != std::string_view::npos;
}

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

bool tiff_has_dng_version_tag(std::span<const std::uint8_t> head, bool le) {
  if (head.size() < 8U) {
    return false;
  }
  const std::uint32_t ifd_off = rd32(head.data() + 4U, le);
  if (static_cast<std::size_t>(ifd_off) + 2U > head.size()) {
    return false;
  }
  const std::uint16_t count = rd16(head.data() + ifd_off, le);
  const std::size_t max_entries =
      std::min<std::size_t>(count, 256U);
  for (std::size_t i = 0; i < max_entries; ++i) {
    const std::size_t pos = static_cast<std::size_t>(ifd_off) + 2U + i * 12U;
    if (pos + 2U > head.size()) {
      break;
    }
    if (rd16(head.data() + pos, le) == 50706U) {  // DNGVersion 0xC612
      return true;
    }
  }
  return false;
}

}  // namespace

format_id identify_format(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < 4U) {
    return format_id::unknown;
  }
  const auto head =
      bytes.subspan(0U, std::min<std::size_t>(bytes.size(), kMaxIdentifyBytes));

  // PNG
  if (head.size() >= 8U &&
      std::memcmp(head.data(), kPngSig.data(), kPngSig.size()) == 0) {
    return format_id::png;
  }
  // WebP (RIFF container)
  if (head.size() >= 12U && std::memcmp(head.data(), "RIFF", 4) == 0 &&
      std::memcmp(head.data() + 8, "WEBP", 4) == 0) {
    return format_id::webp;
  }
  // JPEG
  if (head[0] == 0xFFU && head[1] == 0xD8U && head[2] == 0xFFU) {
    return format_id::jpeg;
  }
  // PSD / PSB
  if (head.size() >= 6U && std::memcmp(head.data(), "8BPS", 4U) == 0) {
    const std::uint16_t ver = rd16(head.data() + 4U, false);
    if (ver == 1U) return format_id::psd;
    if (ver == 2U) return format_id::psb;
  }
  // Paint.NET
  if (std::memcmp(head.data(), "PDN3", 4U) == 0) {
    return format_id::pdn;
  }
  // GIMP XCF
  if (head.size() >= 9U && std::memcmp(head.data(), "gimp xcf ", 9U) == 0) {
    return format_id::xcf;
  }
  // InDesign INDD
  if (head.size() >= 16U &&
      std::memcmp(head.data(), kInddSig.data(), kInddSig.size()) == 0) {
    return format_id::indd;
  }
  // DOS binary EPS
  if (head[0] == 0xC5U && head[1] == 0xD0U && head[2] == 0xD3U &&
      head[3] == 0xC6U) {
    return format_id::eps;
  }
  // PostScript-based EPS or legacy AI
  if (head.size() >= 11U && std::memcmp(head.data(), "%!PS-Adobe-", 11U) == 0) {
    if (contains_ascii(head, "Adobe Illustrator")) {
      return format_id::ai;
    }
    return format_id::eps;
  }
  // PDF vs modern Adobe Illustrator (.ai)
  if (head.size() >= 5U && std::memcmp(head.data(), "%PDF-", 5U) == 0) {
    if (contains_ascii(head, "Adobe Illustrator") ||
        contains_ascii(head, "AIPrivateData") ||
        contains_ascii(head, "AIMetaData")) {
      return format_id::ai;
    }
    return format_id::pdf;
  }
  // ZIP-based OpenRaster (.ora) & Krita (.kra)
  if (head[0] == 'P' && head[1] == 'K' && head[2] == 0x03U &&
      head[3] == 0x04U) {
    if (contains_ascii(head, "image/openraster")) {
      return format_id::ora;
    }
    if (contains_ascii(head, "application/x-krita")) {
      return format_id::kra;
    }
  }
  // TIFF-based: CR2, DNG, NEF, ARW, or baseline/layered TIFF
  const bool tiff_le =
      (head[0] == 'I' && head[1] == 'I' && head[2] == 42U && head[3] == 0U);
  const bool tiff_be =
      (head[0] == 'M' && head[1] == 'M' && head[2] == 0U && head[3] == 42U);
  if (tiff_le || tiff_be) {
    if (head.size() >= 12U && head[8] == 'C' && head[9] == 'R' &&
        head[10] == 2U && head[11] == 0U) {
      return format_id::raw_cr2;
    }
    if (tiff_has_dng_version_tag(head, tiff_le)) {
      return format_id::raw_dng;
    }
    if (contains_ascii(head, "NIKON CORPORATION")) {
      return format_id::raw_nef;
    }
    if (contains_ascii(head, "SONY")) {
      return format_id::raw_arw;
    }
    return format_id::tiff;
  }
  // SVG
  if (contains_ascii(head, "<svg")) {
    return format_id::svg;
  }
  return format_id::unknown;
}

bool is_preserve_only_format(format_id id) {
  switch (id) {
    case format_id::eps:
    case format_id::ai:
    case format_id::indd:
    case format_id::raw_dng:
    case format_id::raw_cr2:
    case format_id::raw_nef:
    case format_id::raw_arw:
      return true;
    default:
      return false;
  }
}

qcore::result<preserved_format_result> preserve_unrendered_format(
    std::span<const std::uint8_t> bytes) {
  const format_id id = identify_format(bytes);
  if (!is_preserve_only_format(id)) {
    return qcore::result<preserved_format_result>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "format is not a preserve-only format", "image"));
  }
  preserved_format_result out;
  out.format = id;
  out.status = "recognised, preserved, not rendered";
  out.preserved_bytes.assign(bytes.begin(), bytes.end());
  return qcore::result<preserved_format_result>::ok(std::move(out));
}

namespace {

// WebP decodes through the PR2 portable decoder (src/webp.cpp); the
// document carries the decoded first frame as a single raster layer,
// mirroring the flattened documents the other codecs produce.
qcore::result<image_document> decode_webp_document(std::span<const std::uint8_t> bytes) {
    const detail::webp_limits limits;
    auto decoded = detail::decode_webp(bytes, limits);
    if (!decoded.has_value()) {
        return qcore::result<image_document>::err(decoded.error());
    }
    image_document document;
    document.width = decoded.value().width;
    document.height = decoded.value().height;
    document.mode = color_mode::rgb;
    document.depth = bit_depth::bits8;
    document.source_format = format_id::webp;
    const auto to_u8 = [](std::span<const std::byte> input) {
        std::vector<std::uint8_t> output;
        output.reserve(input.size());
        for (const std::byte value : input) {
            output.push_back(std::to_integer<std::uint8_t>(value));
        }
        return output;
    };
    document.icc_profile = to_u8(decoded.value().icc_profile);
    document.exif_data = to_u8(decoded.value().exif);
    layer raster;
    raster.id = 1;
    raster.kind = layer_kind::raster;
    raster.name = "Background";
    raster.width = decoded.value().width;
    raster.height = decoded.value().height;
    raster.channel_count = 4;
    raster.pixels = decoded.value().rgba;
    document.layers.push_back(std::move(raster));
    return qcore::result<image_document>::ok(std::move(document));
}

} // namespace

qcore::result<image_document> open_image_document(
    std::span<const std::uint8_t> bytes) {
  const format_id id = identify_format(bytes);
  if (is_preserve_only_format(id)) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kRecognisedNotRendered,
        "recognised, preserved, not rendered", "image"));
  }
  switch (id) {
    case format_id::png:
      return decode_png(bytes);
    case format_id::jpeg:
      return decode_jpeg(bytes);
    case format_id::psd:
    case format_id::psb:
      return decode_psd(bytes);
    case format_id::tiff:
      return decode_tiff(bytes);
    case format_id::ora:
      return decode_ora(bytes);
    case format_id::pdn:
      return decode_pdn(bytes);
    case format_id::kra:
      return decode_kra(bytes);
    case format_id::xcf:
      return decode_xcf(bytes);
    case format_id::svg:
      return import_svg(bytes);
    case format_id::pdf:
      return import_pdf(bytes);
        case format_id::webp:
            return decode_webp_document(bytes);
    default:
      return qcore::result<image_document>::err(qcore::make_error(
          errors::kBadFormat, "unrecognised image format", "image"));
  }
}

}  // namespace qcore::image
