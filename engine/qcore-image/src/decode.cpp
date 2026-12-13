// SPDX-License-Identifier: Proprietary
// qcore-image: canonical decode layer (ORDER 55 rules 38-39, PR 2).
//
// This file wires the existing format codecs behind decode()/decode_bytes()
// without changing their internals. The layer owns everything the codecs do
// not: content sniffing, refuse-before-allocation header gates, structural
// truncation checks, error mapping onto the 4012-4020 codes, document
// flattening, conversion to the canonical working format, ICC colour
// transformation to sRGB, EXIF orientation reporting/application, frame
// counting, and the decode time budget. WebP is decoded by the new WebP
// decoder (webp.cpp) through the same pipeline.
//
// Flattening mapping (document model -> canonical pixels):
//   PNG/TIFF/JPEG/SVG/PDF: the single raster layer.
//   PSD/PSB: the composite image. The #86 PSD codec exposes the merged
//     image as the full-canvas "Background" layer; when no merged image is
//     present the visible layers are composited in document order
//     (bottom first) with normal blending and layer opacity. Layered
//     access remains available through decode_psd().
//   ORA/PDN/KRA/XCF: visible layers composited in document order
//     (bottom first, the order the #86 codecs produce) with normal
//     blending and layer opacity; groups composite their children.
//   Sample conversion: grayscale expands to RGB, CMYK converts with
//     r = (max-c)(max-k)/max (and likewise g, b), Lab documents are
//     refused with kImageDecodeFailed (no corpus case; the ICC path
//     covers Lab-tagged RGB files). 16-bit samples are read in the
//     byte order the format stores (PNG/PSD big-endian, TIFF file
//     order); 32-bit float samples are premultiplied into the float
//     working format before conversion.
#include <algorithm>
#include <optional>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "limits.hpp"
#include "qcore/error.hpp"
#include "qcore/image/colour.hpp"
#include "qcore/image/decode.hpp"
#include "qcore/image/document.hpp"
#include "qcore/image/errors.hpp"
#include "qcore/image/format_errors.hpp"
#include "qcore/image/identify.hpp"
#include "qcore/image/jpeg.hpp"
#include "qcore/image/kra_xcf.hpp"
#include "qcore/image/ora_pdn.hpp"
#include "qcore/image/pdf.hpp"
#include "qcore/image/pixel.hpp"
#include "qcore/image/png.hpp"
#include "qcore/image/psd.hpp"
#include "qcore/image/svg.hpp"
#include "qcore/image/tiff.hpp"
#include "srgb_profile.hpp"
#include "webp.hpp"

namespace qcore::image {
namespace {

static_assert(detail::kImageMaxDecodedBytes == 268435456ULL, "decode.hpp default must mirror limits.hpp");
static_assert(detail::kImageMaxDimension == 300000U, "decode.hpp default must mirror limits.hpp");

using clock_fn = std::function<std::chrono::steady_clock::time_point()>;

struct budget {
    clock_fn now;
    std::chrono::steady_clock::time_point start;

    result<void> check() const {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now() - start);
        if (elapsed.count() > static_cast<long long>(detail::kImageDecodeTimeBudgetMs)) {
            return result<void>::err(make_error(errors::kImageDecodeTimeout,
                                              "image decode exceeded its time budget", "image"));
        }
        return result<void>::ok();
    }
};

error map_codec_error(const error& original) {
    const std::string preserved = "format codec failed (original code " +
                                  std::to_string(original.code) + "): " + original.message;
    int code = errors::kImageDecodeFailed;
    if (original.code == errors::kLimitExceeded) {
        code = errors::kImageDecodedTooLarge;
    } else if (original.code == errors::kRecognisedNotRendered) {
        code = errors::kImageUnsupportedFormat;
    } else if (original.code == errors::kTruncatedDocument) {
        // ORDER 66: a codec that knows its input was cut short says so with its
        // own code instead of relying on the message text matched below.
        code = errors::kImageTruncatedFile;
    } else if (original.code == errors::kBadFormat) {
        std::string lowered = original.message;
        std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lowered.find("truncat") != std::string::npos ||
            lowered.find("unexpected end") != std::string::npos ||
            lowered.find("too short") != std::string::npos) {
            code = errors::kImageTruncatedFile;
        }
    }
    return make_error(code, preserved, "image");
}

std::uint16_t read_u16(std::span<const std::uint8_t> data, std::size_t offset, bool big_endian) {
    if (big_endian) {
        return static_cast<std::uint16_t>((static_cast<std::uint16_t>(data[offset]) << 8) |
                                          data[offset + 1]);
    }
    return static_cast<std::uint16_t>(data[offset] |
                                      (static_cast<std::uint16_t>(data[offset + 1]) << 8));
}

std::uint32_t read_u32(std::span<const std::uint8_t> data, std::size_t offset, bool big_endian) {
    if (big_endian) {
        return (static_cast<std::uint32_t>(data[offset]) << 24) |
               (static_cast<std::uint32_t>(data[offset + 1]) << 16) |
               (static_cast<std::uint32_t>(data[offset + 2]) << 8) | data[offset + 3];
    }
    return static_cast<std::uint32_t>(data[offset]) |
           (static_cast<std::uint32_t>(data[offset + 1]) << 8) |
           (static_cast<std::uint32_t>(data[offset + 2]) << 16) |
           (static_cast<std::uint32_t>(data[offset + 3]) << 24);
}

std::uint64_t read_u64(std::span<const std::uint8_t> data, std::size_t offset, bool big_endian) {
    std::uint64_t value = 0;
    if (big_endian) {
        for (int i = 0; i < 8; ++i) {
            value = (value << 8) | data[offset + static_cast<std::size_t>(i)];
        }
    } else {
        for (int i = 7; i >= 0; --i) {
            value = (value << 8) | data[offset + static_cast<std::size_t>(i)];
        }
    }
    return value;
}

struct header_probe {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t frame_count = 1;
    std::uint32_t orientation = 1;
    bool tiff_big_endian = false;
    bool probed = false;
};

error truncated(const char* message) {
    return make_error(errors::kImageTruncatedFile, message, "image");
}

result<header_probe> probe_png(std::span<const std::uint8_t> data) {
    header_probe probe;
    if (data.size() < 33) {
        return result<header_probe>::err(truncated("PNG file ends inside the IHDR chunk"));
    }
    if (std::memcmp(data.data() + 12, "IHDR", 4) != 0) {
        return result<header_probe>::err(make_error(errors::kImageDecodeFailed, "PNG IHDR chunk missing", "image"));
    }
    probe.width = read_u32(data, 16, true);
    probe.height = read_u32(data, 20, true);
    probe.probed = true;
    std::size_t offset = 8;
    bool saw_iend = false;
    while (offset + 12 <= data.size()) {
        const std::uint32_t length = read_u32(data, offset, true);
        if (offset + 12 + static_cast<std::size_t>(length) > data.size()) {
            return result<header_probe>::err(truncated("PNG chunk runs past the end of the file"));
        }
        if (std::memcmp(data.data() + offset + 4, "acTL", 4) == 0 && length >= 4) {
            probe.frame_count = read_u32(data, offset + 8, true);
            if (probe.frame_count == 0) {
                probe.frame_count = 1;
            }
        }
        if (std::memcmp(data.data() + offset + 4, "IEND", 4) == 0) {
            saw_iend = true;
            break;
        }
        offset += 12 + length;
    }
    if (!saw_iend) {
        return result<header_probe>::err(truncated("PNG file has no IEND chunk"));
    }
    return result<header_probe>::ok(probe);
}

result<header_probe> probe_tiff(std::span<const std::uint8_t> data) {
    header_probe probe;
    if (data.size() < 8) {
        return result<header_probe>::err(truncated("TIFF file ends inside the header"));
    }
    bool big_endian = false;
    if (data[0] == 'M' && data[1] == 'M') {
        big_endian = true;
    } else if (data[0] != 'I' || data[1] != 'I') {
        return result<header_probe>::err(make_error(errors::kImageDecodeFailed, "TIFF byte order missing", "image"));
    }
    probe.tiff_big_endian = big_endian;
    const std::uint16_t magic = read_u16(data, 2, big_endian);
    const bool big_tiff = magic == 43;
    if (magic != 42 && !big_tiff) {
        return result<header_probe>::err(make_error(errors::kImageDecodeFailed, "TIFF magic mismatch", "image"));
    }
    std::uint64_t ifd_offset = 0;
    if (big_tiff) {
        if (data.size() < 16) {
            return result<header_probe>::err(truncated("BigTIFF file ends inside the header"));
        }
        ifd_offset = read_u64(data, 8, big_endian);
    } else {
        ifd_offset = read_u32(data, 4, big_endian);
    }
    std::uint32_t frames = 0;
    std::vector<std::uint64_t> visited;
    while (ifd_offset != 0) {
        if (std::find(visited.begin(), visited.end(), ifd_offset) != visited.end() ||
            frames > 4096) {
            return result<header_probe>::err(
                make_error(errors::kImageDecodeFailed, "TIFF IFD chain loops", "image"));
        }
        visited.push_back(ifd_offset);
        const std::size_t entry_size = big_tiff ? 20 : 12;
        const std::size_t count_size = big_tiff ? 8 : 2;
        if (ifd_offset > data.size() || data.size() - static_cast<std::size_t>(ifd_offset) < count_size) {
            return result<header_probe>::err(truncated("TIFF IFD offset runs past the end of the file"));
        }
        const std::uint64_t entry_count =
            big_tiff ? read_u64(data, static_cast<std::size_t>(ifd_offset), big_endian)
                     : read_u16(data, static_cast<std::size_t>(ifd_offset), big_endian);
        const std::size_t entries_offset = static_cast<std::size_t>(ifd_offset) + count_size;
        const std::size_t next_offset_size = big_tiff ? 8 : 4;
        // entry_count comes from the file. Multiply in 64 bits and compare
        // against the bytes that are actually left, so neither the multiply
        // nor the add can wrap.
        const std::size_t remaining = data.size() - entries_offset;
        if (remaining < next_offset_size ||
            entry_count > static_cast<std::uint64_t>((remaining - next_offset_size) / entry_size)) {
            return result<header_probe>::err(truncated("TIFF IFD entries run past the end of the file"));
        }
        ++frames;
        const bool first = frames == 1;
        std::vector<std::uint64_t> strip_offsets;
        std::vector<std::uint64_t> strip_counts;
        for (std::uint64_t i = 0; i < entry_count; ++i) {
            const std::size_t entry = entries_offset + static_cast<std::size_t>(i) * entry_size;
            const std::uint16_t tag = read_u16(data, entry, big_endian);
            const std::uint16_t type = read_u16(data, entry + 2, big_endian);
            const std::uint64_t count =
                big_tiff ? read_u64(data, entry + 4, big_endian)
                         : read_u32(data, entry + 4, big_endian);
            const std::size_t value_offset = entry + (big_tiff ? 12 : 8);
            const auto scalar = [&]() -> std::uint64_t {
                if (type == 3) {
                    return read_u16(data, value_offset, big_endian);
                }
                if (type == 4) {
                    return read_u32(data, value_offset, big_endian);
                }
                if (type == 16 && big_tiff) {
                    return read_u64(data, value_offset, big_endian);
                }
                return read_u16(data, value_offset, big_endian);
            };
            const auto array_values = [&](std::vector<std::uint64_t>& out) {
                const std::size_t elem_size = type == 3 ? 2 : (type == 16 ? 8 : 4);
                const std::size_t inline_capacity = big_tiff ? 8 : 4;
                std::size_t base = value_offset;
                if (count * elem_size > inline_capacity) {
                    base = static_cast<std::size_t>(
                        big_tiff ? read_u64(data, value_offset, big_endian)
                                 : read_u32(data, value_offset, big_endian));
                    if (base + count * elem_size > data.size()) {
                        return false;
                    }
                }
                for (std::uint64_t k = 0; k < count && k < 1000000; ++k) {
                    const std::size_t at = base + static_cast<std::size_t>(k) * elem_size;
                    out.push_back(type == 3   ? read_u16(data, at, big_endian)
                                  : type == 16 ? read_u64(data, at, big_endian)
                                               : read_u32(data, at, big_endian));
                }
                return true;
            };
            if (first && tag == 256) {
                probe.width = static_cast<std::uint32_t>(scalar());
            } else if (first && tag == 257) {
                probe.height = static_cast<std::uint32_t>(scalar());
            } else if (first && tag == 274) {
                probe.orientation = static_cast<std::uint32_t>(scalar());
            } else if (tag == 273 || tag == 324) {
                if (!array_values(strip_offsets)) {
                    return result<header_probe>::err(truncated("TIFF strip offsets run past the file"));
                }
            } else if (tag == 279 || tag == 325) {
                if (!array_values(strip_counts)) {
                    return result<header_probe>::err(truncated("TIFF strip counts run past the file"));
                }
            }
        }
        if (strip_offsets.size() == strip_counts.size()) {
            for (std::size_t i = 0; i < strip_offsets.size(); ++i) {
                if (strip_offsets[i] + strip_counts[i] > data.size()) {
                    return result<header_probe>::err(truncated("TIFF strip data runs past the file"));
                }
            }
        }
        const std::size_t next_at = entries_offset + static_cast<std::size_t>(entry_count) * entry_size;
        ifd_offset = big_tiff ? read_u64(data, next_at, big_endian)
                              : read_u32(data, next_at, big_endian);
    }
    if (frames == 0) {
        return result<header_probe>::err(truncated("TIFF file has no IFD"));
    }
    probe.frame_count = frames;
    probe.probed = true;
    return result<header_probe>::ok(probe);
}

result<header_probe> probe_psd(std::span<const std::uint8_t> data) {
    header_probe probe;
    if (data.size() < 26) {
        return result<header_probe>::err(truncated("PSD file ends inside the header"));
    }
    const std::uint16_t version = read_u16(data, 4, true);
    const bool psb = version == 2;
    probe.height = read_u32(data, 14, true);
    probe.width = read_u32(data, 18, true);
    probe.probed = true;
    std::size_t offset = 26;
    const auto skip_section = [&](std::size_t length_size) -> result<void> {
        if (offset + length_size > data.size()) {
            return result<void>::err(truncated("PSD section length runs past the file"));
        }
        const std::uint64_t length =
            length_size == 8 ? read_u64(data, offset, true) : read_u32(data, offset, true);
        offset += length_size;
        if (offset + length > data.size()) {
            return result<void>::err(truncated("PSD section data runs past the file"));
        }
        offset += static_cast<std::size_t>(length);
        return result<void>::ok();
    };
    if (auto step = skip_section(4); !step.has_value()) {
        return result<header_probe>::err(step.error());
    }
    if (auto step = skip_section(4); !step.has_value()) {
        return result<header_probe>::err(step.error());
    }
    if (auto step = skip_section(psb ? 8 : 4); !step.has_value()) {
        return result<header_probe>::err(step.error());
    }
    if (offset + 2 > data.size()) {
        return result<header_probe>::err(truncated("PSD merged image data missing"));
    }
    return result<header_probe>::ok(probe);
}

result<header_probe> probe_jpeg(std::span<const std::uint8_t> data) {
    header_probe probe;
    bool saw_eoi = false;
    for (std::size_t i = 0; i + 1 < data.size(); ++i) {
        if (data[i] == 0xff && data[i + 1] == 0xd9) {
            saw_eoi = true;
        }
    }
    if (!saw_eoi) {
        return result<header_probe>::err(truncated("JPEG file has no end-of-image marker"));
    }
    std::size_t offset = 2;
    while (offset + 4 <= data.size()) {
        if (data[offset] != 0xff) {
            break;
        }
        const std::uint8_t marker = data[offset + 1];
        if (marker == 0xd8 || marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) {
            offset += 2;
            continue;
        }
        const std::uint16_t length = read_u16(data, offset + 2, true);
        if (length < 2 || offset + 2 + length > data.size()) {
            return result<header_probe>::err(truncated("JPEG segment runs past the file"));
        }
        if (marker == 0xc0 || marker == 0xc1 || marker == 0xc2) {
            if (length < 7) {
                return result<header_probe>::err(truncated("JPEG frame header is short"));
            }
            probe.height = read_u16(data, offset + 5, true);
            probe.width = read_u16(data, offset + 7, true);
            probe.probed = true;
            return result<header_probe>::ok(probe);
        }
        if (marker == 0xda) {
            break;
        }
        offset += 2 + length;
    }
    return result<header_probe>::ok(probe);
}

std::uint32_t exif_orientation(std::span<const std::uint8_t> exif) {
    std::size_t base = 0;
    if (exif.size() >= 6 && std::memcmp(exif.data(), "Exif\0\0", 6) == 0) {
        base = 6;
    }
    if (exif.size() < base + 8) {
        return 1;
    }
    bool big_endian = false;
    if (exif[base] == 'M' && exif[base + 1] == 'M') {
        big_endian = true;
    } else if (exif[base] != 'I' || exif[base + 1] != 'I') {
        return 1;
    }
    if (read_u16(exif, base + 2, big_endian) != 42) {
        return 1;
    }
    const std::size_t ifd = base + read_u32(exif, base + 4, big_endian);
    if (ifd + 2 > exif.size()) {
        return 1;
    }
    const std::uint16_t count = read_u16(exif, ifd, big_endian);
    if (ifd + 2 + static_cast<std::size_t>(count) * 12 > exif.size()) {
        return 1;
    }
    for (std::uint16_t i = 0; i < count; ++i) {
        const std::size_t entry = ifd + 2 + static_cast<std::size_t>(i) * 12;
        if (read_u16(exif, entry, big_endian) == 274) {
            const std::uint32_t value = read_u16(exif, entry + 8, big_endian);
            return value >= 1 && value <= 8 ? value : 1;
        }
    }
    return 1;
}

struct sample_source {
    bit_depth depth = bit_depth::bits8;
    color_mode mode = color_mode::rgb;
    bool big_endian_samples = false;
};

std::uint16_t read_sample16(const std::uint8_t* at, const sample_source& source) {
    if (source.depth == bit_depth::bits8) {
        return static_cast<std::uint16_t>(static_cast<std::uint16_t>(*at) * 257u);
    }
    if (source.big_endian_samples) {
        return static_cast<std::uint16_t>((static_cast<std::uint16_t>(at[0]) << 8) | at[1]);
    }
    return static_cast<std::uint16_t>(at[0] | (static_cast<std::uint16_t>(at[1]) << 8));
}

float read_sample_float(const std::uint8_t* at, const sample_source& source) {
    std::uint32_t bits = 0;
    if (source.big_endian_samples) {
        bits = (static_cast<std::uint32_t>(at[0]) << 24) |
               (static_cast<std::uint32_t>(at[1]) << 16) |
               (static_cast<std::uint32_t>(at[2]) << 8) | at[3];
    } else {
        bits = static_cast<std::uint32_t>(at[0]) | (static_cast<std::uint32_t>(at[1]) << 8) |
               (static_cast<std::uint32_t>(at[2]) << 16) |
               (static_cast<std::uint32_t>(at[3]) << 24);
    }
    float value = 0;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

int bytes_per_sample(const sample_source& source) {
    switch (source.depth) {
        case bit_depth::bits8:
            return 1;
        case bit_depth::bits16:
            return 2;
        case bit_depth::bits32:
            return 4;
    }
    return 1;
}

// Expand one layer into straight-alpha RGBA16 samples (or premultiplied
// float RGBA for 32-bit documents, flagged by the caller through depth).
result<std::vector<std::uint16_t>> layer_to_rgba16(const layer& item,
                                                   const sample_source& source) {
    const int channels = static_cast<int>(item.channel_count);
    const int bps = bytes_per_sample(source);
    const std::size_t pixel_count = static_cast<std::size_t>(item.width) * item.height;
    if (item.pixels.size() < pixel_count * static_cast<std::size_t>(channels) *
                                  static_cast<std::size_t>(bps)) {
        return result<std::vector<std::uint16_t>>::err(make_error(errors::kImageDecodeFailed,
                                          "decoded layer pixel data is short", "image"));
    }
    std::vector<std::uint16_t> out(pixel_count * 4, 0);
    for (std::size_t i = 0; i < pixel_count; ++i) {
        const std::uint8_t* at = item.pixels.data() + i * static_cast<std::size_t>(channels) * bps;
        const auto sample = [&](int channel) -> std::uint16_t {
            return read_sample16(at + static_cast<std::size_t>(channel) * bps, source);
        };
        std::uint16_t r = 0;
        std::uint16_t g = 0;
        std::uint16_t b = 0;
        std::uint16_t a = 65535;
        if (source.mode == color_mode::grayscale) {
            r = g = b = sample(0);
            if (channels >= 2) {
                a = sample(1);
            }
        } else if (source.mode == color_mode::cmyk) {
            if (channels < 4) {
                return result<std::vector<std::uint16_t>>::err(make_error(errors::kImageDecodeFailed,
                                                  "CMYK layer has too few channels", "image"));
            }
            const std::uint32_t c = sample(0);
            const std::uint32_t m = sample(1);
            const std::uint32_t y = sample(2);
            const std::uint32_t k = sample(3);
            r = static_cast<std::uint16_t>(((65535u - c) * (65535u - k) + 32767u) / 65535u);
            g = static_cast<std::uint16_t>(((65535u - m) * (65535u - k) + 32767u) / 65535u);
            b = static_cast<std::uint16_t>(((65535u - y) * (65535u - k) + 32767u) / 65535u);
            if (channels >= 5) {
                a = sample(4);
            }
        } else if (source.mode == color_mode::rgb) {
            if (channels == 1) {
                r = g = b = sample(0);
            } else if (channels == 2) {
                r = g = b = sample(0);
                a = sample(1);
            } else {
                r = sample(0);
                g = sample(1);
                b = sample(2);
                if (channels >= 4) {
                    a = sample(3);
                }
            }
        } else {
            return result<std::vector<std::uint16_t>>::err(make_error(
                errors::kImageDecodeFailed,
                "Lab colour documents are not supported by the canonical decode entry", "image"));
        }
        out[i * 4 + 0] = r;
        out[i * 4 + 1] = g;
        out[i * 4 + 2] = b;
        out[i * 4 + 3] = a;
    }
    return result<std::vector<std::uint16_t>>::ok(std::move(out));
}

// Canvas size in pixels for the flattening pass.
struct canvas_size {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

void composite_over(std::vector<std::uint16_t>& canvas, canvas_size size,
                    const std::vector<std::uint16_t>& layer_pixels, const layer& item,
                    std::uint32_t opacity) {
    const std::uint32_t canvas_width = size.width;
    const std::uint32_t canvas_height = size.height;
    for (std::uint32_t y = 0; y < item.height; ++y) {
        const std::int64_t dst_y = static_cast<std::int64_t>(item.y) + y;
        if (dst_y < 0 || dst_y >= canvas_height) {
            continue;
        }
        for (std::uint32_t x = 0; x < item.width; ++x) {
            const std::int64_t dst_x = static_cast<std::int64_t>(item.x) + x;
            if (dst_x < 0 || dst_x >= canvas_width) {
                continue;
            }
            const std::size_t src = (static_cast<std::size_t>(y) * item.width + x) * 4;
            const std::size_t dst =
                (static_cast<std::size_t>(dst_y) * canvas_width + static_cast<std::size_t>(dst_x)) *
                4;
            const std::uint32_t src_a =
                (static_cast<std::uint32_t>(layer_pixels[src + 3]) * opacity + 127) / 255;
            if (src_a == 0) {
                continue;
            }
            const std::uint32_t dst_a = canvas[dst + 3];
            const std::uint32_t out_a = src_a + (dst_a * (65535 - src_a) + 32767) / 65535;
            for (int channel = 0; channel < 3; ++channel) {
                const std::uint32_t src_c = layer_pixels[src + channel];
                const std::uint32_t dst_c = canvas[dst + channel];
                const std::uint64_t premul = static_cast<std::uint64_t>(src_c) * src_a +
                                             static_cast<std::uint64_t>(dst_c) * dst_a *
                                                 (65535 - src_a) / 65535;
                canvas[dst + channel] =
                    out_a == 0 ? 0
                               : static_cast<std::uint16_t>((premul + out_a / 2) / out_a);
            }
            canvas[dst + 3] = static_cast<std::uint16_t>(out_a);
        }
    }
}

result<void> composite_layers(const std::vector<layer>& layers,
                              std::vector<std::uint16_t>& canvas, std::uint32_t canvas_width,
                              std::uint32_t canvas_height, const sample_source& source,
                              std::uint32_t parent_opacity) {
    for (const layer& item : layers) {
        if (!item.visible) {
            continue;
        }
        const std::uint32_t opacity =
            (static_cast<std::uint32_t>(item.opacity) * parent_opacity + 127) / 255;
        if (item.kind == layer_kind::group) {
            if (auto step = composite_layers(item.children, canvas, canvas_width, canvas_height,
                                             source, opacity);
                !step.has_value()) {
                return step;
            }
            continue;
        }
        if (item.width == 0 || item.height == 0 || item.pixels.empty()) {
            continue;
        }
        auto pixels = layer_to_rgba16(item, source);
        if (!pixels.has_value()) {
            return result<void>::err(pixels.error());
        }
        composite_over(canvas, {canvas_width, canvas_height}, pixels.value(), item, opacity);
    }
    return result<void>::ok();
}

result<std::vector<std::uint16_t>> flatten_document(const image_document& doc,
                                                    source_format source,
                                                    bool tiff_big_endian) {
    sample_source samples;
    samples.depth = doc.depth;
    samples.mode = doc.mode;
    samples.big_endian_samples =
        source == source_format::png || source == source_format::psd ||
        source == source_format::psb || (source == source_format::tiff && tiff_big_endian);
    if (doc.layers.empty()) {
        return result<std::vector<std::uint16_t>>::err(
            make_error(errors::kImageDecodeFailed, "decoded document has no layers", "image"));
    }
    const bool layered = source == source_format::psd || source == source_format::psb ||
                         source == source_format::ora || source == source_format::pdn ||
                         source == source_format::kra || source == source_format::xcf;
    if (!layered) {
        const layer& only = doc.layers.front();
        if (only.width != doc.width || only.height != doc.height) {
            return result<std::vector<std::uint16_t>>::err(make_error(errors::kImageDecodeFailed,
                                              "decoded layer size does not match the document", "image"));
        }
        return layer_to_rgba16(only, samples);
    }
    if (source == source_format::psd || source == source_format::psb) {
        for (auto it = doc.layers.rbegin(); it != doc.layers.rend(); ++it) {
            if (it->name == "Background" && it->width == doc.width && it->height == doc.height &&
                it->x == 0 && it->y == 0 && it->kind == layer_kind::raster) {
                return layer_to_rgba16(*it, samples);
            }
        }
    }
    std::vector<std::uint16_t> canvas(static_cast<std::size_t>(doc.width) * doc.height * 4, 0);
    if (auto step = composite_layers(doc.layers, canvas, doc.width, doc.height, samples, 255);
        !step.has_value()) {
        return result<std::vector<std::uint16_t>>::err(step.error());
    }
    return result<std::vector<std::uint16_t>>::ok(canvas);
}

result<pixel_buffer> rgba16_to_straight(const std::vector<std::uint16_t>& rgba,
                                         std::uint32_t width, std::uint32_t height,
                                         bit_depth depth) {
    if (depth == bit_depth::bits32) {
        return result<pixel_buffer>::err(make_error(errors::kImageDecodeFailed,
                                          "32-bit documents take the float path", "image"));
    }
    std::vector<std::byte> bytes(rgba.size() * 2);
    for (std::size_t i = 0; i < rgba.size(); ++i) {
        bytes[i * 2] = static_cast<std::byte>(rgba[i] & 0xffu);
        bytes[i * 2 + 1] = static_cast<std::byte>((rgba[i] >> 8) & 0xffu);
    }
    auto straight = pixel_buffer::from_bytes(pixel_format::rgba16_unorm_straight,
                                             image_dimensions{width, height}, bytes);
    if (!straight.has_value()) {
        return result<pixel_buffer>::err(straight.error());
    }
    return result<pixel_buffer>::ok(std::move(straight).take_value());
}

result<pixel_buffer> float_document_to_straight(const image_document& doc, source_format source,
                                                 bool tiff_big_endian) {
    if (doc.layers.empty()) {
        return result<pixel_buffer>::err(
            make_error(errors::kImageDecodeFailed, "decoded document has no layers", "image"));
    }
    sample_source samples;
    samples.depth = doc.depth;
    samples.mode = doc.mode;
    // PSD and PSB are NOT big-endian here: decode_psd already converts every
    // 4-byte-sample plane to host order as it decodes it
    // (convert_plane_be32_to_host_float, psd.cpp:357/1128/1164), because this
    // function only ever sees a 32-bit document. Marking them big-endian
    // swapped the samples a second time and turned the floats into subnormals
    // and NaNs, which the conversion below then clamped to zero.
    //
    // The 16-bit path is the opposite and stays as it is: flatten_document
    // reads 16-bit PSD planes that psd.cpp never converts, so for those the
    // big-endian flag is correct.
    samples.big_endian_samples =
        source == source_format::tiff && tiff_big_endian;
    const layer* chosen = &doc.layers.front();
    if (source == source_format::psd || source == source_format::psb) {
        for (auto it = doc.layers.rbegin(); it != doc.layers.rend(); ++it) {
            if (it->name == "Background" && it->width == doc.width && it->height == doc.height) {
                chosen = &*it;
                break;
            }
        }
    }
    const int channels = static_cast<int>(chosen->channel_count);
    const std::size_t pixel_count = static_cast<std::size_t>(doc.width) * doc.height;
    if (chosen->pixels.size() < pixel_count * static_cast<std::size_t>(channels) * 4 ||
        chosen->width != doc.width || chosen->height != doc.height) {
        return result<pixel_buffer>::err(make_error(errors::kImageDecodeFailed,
                                          "32-bit layer does not cover the document", "image"));
    }
    auto straight = pixel_buffer::create(pixel_format::rgba16_unorm_straight,
                                       image_dimensions{doc.width, doc.height});
    if (!straight.has_value()) {
        return result<pixel_buffer>::err(straight.error());
    }
    auto straight_pixels = std::move(straight).take_value();
    std::span<std::byte> out = straight_pixels.mutable_bytes();
    const auto write_u16 = [&](std::size_t offset, float value) {
      const double clamped = value < 0.0F ? 0.0 : (value > 1.0F ? 1.0 : static_cast<double>(value));
      const auto sample = static_cast<std::uint16_t>(std::floor(clamped * 65535.0 + 0.5));
      out[offset] = static_cast<std::byte>(sample & 0xffU);
      out[offset + 1] = static_cast<std::byte>((sample >> 8) & 0xffU);
    };
    for (std::size_t i = 0; i < pixel_count; ++i) {
        const std::uint8_t* at = chosen->pixels.data() + i * static_cast<std::size_t>(channels) * 4;
        float r = 0;
        float g = 0;
        float b = 0;
        float a = 1.0f;
        if (doc.mode == color_mode::grayscale) {
            r = g = b = read_sample_float(at, samples);
            if (channels >= 2) {
                a = read_sample_float(at + 4, samples);
            }
        } else if (doc.mode == color_mode::rgb) {
            r = read_sample_float(at, samples);
            g = channels >= 2 ? read_sample_float(at + 4, samples) : r;
            b = channels >= 3 ? read_sample_float(at + 8, samples) : r;
            if (channels >= 4) {
                a = read_sample_float(at + 12, samples);
            }
        } else {
            return result<pixel_buffer>::err(make_error(
                errors::kImageDecodeFailed,
                "32-bit CMYK/Lab documents are not supported by the canonical decode entry", "image"));
        }
        write_u16(i * 8 + 0, r);
        write_u16(i * 8 + 2, g);
        write_u16(i * 8 + 4, b);
        write_u16(i * 8 + 6, a);
    }
    return result<pixel_buffer>::ok(std::move(straight_pixels));
}

result<pixel_buffer> apply_orientation(const pixel_buffer& source, std::uint32_t orientation) {
    if (orientation <= 1 || orientation > 8) {
        return result<pixel_buffer>::ok(source);
    }
    const std::uint32_t width = source.width();
    const std::uint32_t height = source.height();
    const bool swap = orientation >= 5;
    const std::uint32_t out_width = swap ? height : width;
    const std::uint32_t out_height = swap ? width : height;
    auto out = pixel_buffer::create(source.format(), image_dimensions{out_width, out_height});
    if (!out.has_value()) {
        return result<pixel_buffer>::err(out.error());
    }
    const std::size_t bpp = bytes_per_pixel(source.format());
    const std::span<const std::byte> in = source.bytes();
    auto out_pixels = std::move(out).take_value();
    std::span<std::byte> dst = out_pixels.mutable_bytes();
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            std::uint32_t dx = x;
            std::uint32_t dy = y;
            switch (orientation) {
                case 2:
                    dx = width - 1 - x;
                    break;
                case 3:
                    dx = width - 1 - x;
                    dy = height - 1 - y;
                    break;
                case 4:
                    dy = height - 1 - y;
                    break;
                case 5:
                    dx = y;
                    dy = x;
                    break;
                case 6:
                    dx = height - 1 - y;
                    dy = x;
                    break;
                case 7:
                    dx = height - 1 - y;
                    dy = width - 1 - x;
                    break;
                case 8:
                    dx = y;
                    dy = width - 1 - x;
                    break;
                default:
                    break;
            }
            std::memcpy(dst.data() + (static_cast<std::size_t>(dy) * out_width + dx) * bpp,
                        in.data() + (static_cast<std::size_t>(y) * width + x) * bpp, bpp);
        }
    }
    return result<pixel_buffer>::ok(std::move(out_pixels));
}

result<profiled_image> wrap_colour(pixel_buffer straight, std::span<const std::byte> embedded,
                                  const budget& time_budget) {
  // Colour transforms run on straight-alpha pixels; premultiplication to the
  // canonical working format happens last so semi-transparent pixels keep
  // full precision through the transform.
  if (embedded.empty()) {
    auto premul = convert(straight, pixel_format::rgba16_unorm_premul);
    if (!premul.has_value()) {
      return result<profiled_image>::err(premul.error());
    }
    return result<profiled_image>::ok(profiled_image::untagged(std::move(premul).take_value()));
  }
  auto profile = colour_profile::from_icc(embedded);
  if (!profile.has_value()) {
    return result<profiled_image>::err(profile.error());
  }
  if (profile.value() == colour_profile::srgb()) {
    auto premul = convert(straight, pixel_format::rgba16_unorm_premul);
    if (!premul.has_value()) {
      return result<profiled_image>::err(premul.error());
    }
    return profiled_image::create(std::move(premul).take_value(), embedded);
  }
  if (auto step = time_budget.check(); !step.has_value()) {
    return result<profiled_image>::err(step.error());
  }
  auto wrapped = profiled_image::create(std::move(straight), embedded);
  if (!wrapped.has_value()) {
    return result<profiled_image>::err(wrapped.error());
  }
  auto transformed =
      transform_image(wrapped.value(), colour_profile::srgb(), pixel_format::rgba16_unorm_straight);
  if (!transformed.has_value()) {
    return result<profiled_image>::err(transformed.error());
  }
  auto premul = convert(transformed.value(), pixel_format::rgba16_unorm_premul);
  if (!premul.has_value()) {
    return result<profiled_image>::err(premul.error());
  }
  return profiled_image::create(std::move(premul).take_value(),
                                std::span<const std::byte>(detail::kSrgbIccProfile));
}

struct decoded_parts {
    std::optional<pixel_buffer> straight;
    std::vector<std::byte> embedded_profile;
    std::vector<std::byte> exif;
    std::vector<std::byte> xmp;
    std::uint32_t frame_count = 1;
    std::uint32_t orientation = 1;
};

result<decoded_image> finish_decode(decoded_parts parts, source_format source,
                                    const decode_options& options, const budget& time_budget) {
    if (auto step = time_budget.check(); !step.has_value()) {
        return result<decoded_image>::err(step.error());
    }
    if (!parts.straight.has_value()) {
        // Internal invariant: every decode path that reaches here has pixels.
        return result<decoded_image>::err(
            make_error(errors::kImageDecodeFailed, "decode finished without pixels", "image"));
    }
    bool orientation_applied = false;
    if (options.apply_orientation && parts.orientation != 1) {
        auto rotated = apply_orientation(*parts.straight, parts.orientation);
        if (!rotated.has_value()) {
            return result<decoded_image>::err(rotated.error());
        }
        parts.straight = std::move(rotated).take_value();
        orientation_applied = true;
    }
    auto profiled = wrap_colour(std::move(*parts.straight), parts.embedded_profile, time_budget);
    if (!profiled.has_value()) {
        return result<decoded_image>::err(profiled.error());
    }
    const bool first_frame_only_applied = parts.frame_count > detail::kImageMaxFramesRead;
    return result<decoded_image>::ok(decoded_image(std::move(profiled).value(), source, std::move(parts.embedded_profile),
                         parts.frame_count, first_frame_only_applied, parts.orientation,
                         orientation_applied, std::move(parts.exif), std::move(parts.xmp)));
}

// ORDER 66: a container that ends early is a truncated file, not a merely
// malformed one. The ZIP readers (KRA, ORA) and the PDF reader report a
// missing central directory or trailer as kBadFormat, which is the right code
// for "these bytes are wrong" but the wrong one for "this file was cut short".
// The decode layer holds the whole file, so it classifies truncation here,
// beside the PNG, TIFF, PSD and JPEG structural probes.
result<void> check_container_complete(std::span<const std::uint8_t> data,
                                      source_format source) {
    if (source == source_format::kra || source == source_format::ora) {
        constexpr std::size_t kEocdBytes = 22U;
        constexpr std::size_t kMaxZipComment = 65535U;
        if (data.size() < kEocdBytes) {
            return result<void>::err(
                truncated("ZIP archive is shorter than its end record"));
        }
        const std::size_t oldest = data.size() > kEocdBytes + kMaxZipComment
                                       ? data.size() - (kEocdBytes + kMaxZipComment)
                                       : 0U;
        std::size_t eocd = data.size();
        for (std::size_t i = data.size() - kEocdBytes;; --i) {
            if (data[i] == 0x50U && data[i + 1U] == 0x4BU && data[i + 2U] == 0x05U &&
                data[i + 3U] == 0x06U) {
                eocd = i;
                break;
            }
            if (i == oldest) {
                break;
            }
        }
        if (eocd == data.size()) {
            return result<void>::err(
                truncated("ZIP archive ends without a central directory"));
        }
        const std::uint32_t directory_size = read_u32(data, eocd + 12U, false);
        const std::uint32_t directory_offset = read_u32(data, eocd + 16U, false);
        if (static_cast<std::size_t>(directory_offset) + directory_size > data.size()) {
            return result<void>::err(
                truncated("ZIP central directory runs past the end of the file"));
        }
        return result<void>::ok();
    }
    if (source == source_format::pdf) {
        constexpr std::size_t kTrailerWindow = 1024U;
        const std::size_t oldest =
            data.size() > kTrailerWindow ? data.size() - kTrailerWindow : 0U;
        bool end_marker = false;
        for (std::size_t i = oldest; i + 5U <= data.size(); ++i) {
            if (data[i] == '%' && data[i + 1U] == '%' && data[i + 2U] == 'E' &&
                data[i + 3U] == 'O' && data[i + 4U] == 'F') {
                end_marker = true;
                break;
            }
        }
        if (!end_marker) {
            return result<void>::err(
                truncated("PDF file ends without an end-of-file marker"));
        }
        return result<void>::ok();
    }
    return result<void>::ok();
}

result<decoded_parts> decode_document_bytes(std::span<const std::uint8_t> data,
                                            source_format source, const decode_options& options,
                                            const budget& time_budget) {
    if (auto complete = check_container_complete(data, source); !complete.has_value()) {
        return result<decoded_parts>::err(complete.error());
    }
    header_probe probe;
    result<header_probe> probed = result<header_probe>::ok(header_probe{});
    bool have_probe = false;
    if (source == source_format::png) {
        probed = probe_png(data);
        have_probe = true;
    } else if (source == source_format::tiff) {
        probed = probe_tiff(data);
        have_probe = true;
    } else if (source == source_format::psd || source == source_format::psb) {
        probed = probe_psd(data);
        have_probe = true;
    } else if (source == source_format::jpeg) {
        probed = probe_jpeg(data);
        have_probe = true;
    }
    if (have_probe) {
        if (!probed.has_value()) {
            return result<decoded_parts>::err(probed.error());
        }
        probe = probed.value();
        if (probe.probed) {
            auto gate = detail::checked_decoded_bytes({probe.width, probe.height, 8, options.max_dimension, options.max_decoded_bytes});
            if (!gate.has_value()) {
                return result<decoded_parts>::err(gate.error());
            }
        }
    }
    if (auto step = time_budget.check(); !step.has_value()) {
        return result<decoded_parts>::err(step.error());
    }
    result<image_document> document = result<image_document>::err(
        make_error(errors::kImageDecodeFailed, "no codec selected", "image"));
    switch (source) {
        case source_format::png:
            document = decode_png(data);
            break;
        case source_format::tiff:
            document = decode_tiff(data);
            break;
        case source_format::psd:
        case source_format::psb:
            document = decode_psd(data);
            break;
        case source_format::jpeg:
            document = decode_jpeg(data);
            break;
        case source_format::ora:
            document = decode_ora(data);
            break;
        case source_format::pdn:
            document = decode_pdn(data);
            break;
        case source_format::kra:
            document = decode_kra(data);
            break;
        case source_format::xcf:
            document = decode_xcf(data);
            break;
        case source_format::svg:
            document = import_svg(data);
            break;
        case source_format::pdf:
            document = import_pdf(data);
            break;
        case source_format::webp:
            break;
    }
    if (!document.has_value()) {
        return result<decoded_parts>::err(map_codec_error(document.error()));
    }
    if (auto step = time_budget.check(); !step.has_value()) {
        return result<decoded_parts>::err(step.error());
    }
    auto gate = detail::checked_decoded_bytes({document.value().width, document.value().height, 8,
                                               options.max_dimension, options.max_decoded_bytes});
    if (!gate.has_value()) {
        return result<decoded_parts>::err(gate.error());
    }
    decoded_parts parts;
    parts.frame_count = probe.frame_count;
    parts.orientation = probe.orientation;
    if (source != source_format::tiff && !document.value().exif_data.empty()) {
        parts.orientation = exif_orientation(document.value().exif_data);
    }
    parts.embedded_profile.assign(
        reinterpret_cast<const std::byte*>(document.value().icc_profile.data()),
        reinterpret_cast<const std::byte*>(document.value().icc_profile.data() +
                                           document.value().icc_profile.size()));
    parts.exif.assign(reinterpret_cast<const std::byte*>(document.value().exif_data.data()),
                      reinterpret_cast<const std::byte*>(document.value().exif_data.data() +
                                                         document.value().exif_data.size()));
    if (document.value().depth == bit_depth::bits32) {
        auto straight = float_document_to_straight(document.value(), source, probe.tiff_big_endian);
        if (!straight.has_value()) {
            return result<decoded_parts>::err(straight.error());
        }
        parts.straight = std::move(straight).take_value();
        return result<decoded_parts>::ok(std::move(parts));
    }
    auto flattened = flatten_document(document.value(), source, probe.tiff_big_endian);
    if (!flattened.has_value()) {
        return result<decoded_parts>::err(flattened.error());
    }
    auto straight = rgba16_to_straight(flattened.value(), document.value().width, document.value().height,
                                         document.value().depth);
    if (!straight.has_value()) {
        return result<decoded_parts>::err(straight.error());
    }
    parts.straight = std::move(straight).take_value();
    return result<decoded_parts>::ok(std::move(parts));
}

result<decoded_parts> decode_webp_bytes(std::span<const std::uint8_t> data,
                                        const decode_options& options,
                                        const budget& time_budget) {
    auto probe = detail::probe_webp(data);
    if (!probe.has_value()) {
        return result<decoded_parts>::err(probe.error());
    }
    auto gate = detail::checked_decoded_bytes({probe.value().width, probe.value().height, 8,
                                               options.max_dimension, options.max_decoded_bytes});
    if (!gate.has_value()) {
        return result<decoded_parts>::err(gate.error());
    }
    if (auto step = time_budget.check(); !step.has_value()) {
        return result<decoded_parts>::err(step.error());
    }
    detail::webp_limits limits;
    limits.max_dimension = options.max_dimension;
    limits.max_decoded_bytes = options.max_decoded_bytes;
    auto decoded = detail::decode_webp(data, limits);
    if (!decoded.has_value()) {
        return result<decoded_parts>::err(decoded.error());
    }
    if (auto step = time_budget.check(); !step.has_value()) {
        return result<decoded_parts>::err(step.error());
    }
    std::vector<std::byte> bytes(decoded.value().rgba.size());
    std::memcpy(bytes.data(), decoded.value().rgba.data(), decoded.value().rgba.size());
    auto straight = pixel_buffer::from_bytes(pixel_format::rgba8_unorm_straight,
                                             image_dimensions{decoded.value().width, decoded.value().height},
                                             bytes);
    if (!straight.has_value()) {
        return result<decoded_parts>::err(straight.error());
    }
    auto straight16 = convert(straight.value(), pixel_format::rgba16_unorm_straight);
    if (!straight16.has_value()) {
        return result<decoded_parts>::err(straight16.error());
    }
    decoded_parts parts;
    parts.straight = straight16.value();
    parts.embedded_profile = decoded.value().icc_profile;
    parts.exif = decoded.value().exif;
    parts.xmp = decoded.value().xmp;
    parts.frame_count = decoded.value().frame_count;
    if (!parts.exif.empty()) {
        std::vector<std::uint8_t> exif_bytes(parts.exif.size());
        std::memcpy(exif_bytes.data(), parts.exif.data(), parts.exif.size());
        parts.orientation = exif_orientation(exif_bytes);
    }
    return result<decoded_parts>::ok(std::move(parts));
}

}  // namespace

result<decoded_image> decode_bytes(std::span<const std::byte> bytes,
                                   const decode_options& options) {
    budget time_budget;
    time_budget.now = options.now ? options.now
                                  : clock_fn{[] { return std::chrono::steady_clock::now(); }};
    time_budget.start = time_budget.now();
    if (!options.first_frame_only) {
        return result<decoded_image>::err(make_error(
            errors::kImageMultiFrameUnsupported,
            "multi-frame decode is not supported in v1; first_frame_only must be true", "image"));
    }
    if (bytes.size() > detail::kImageMaxFileBytes) {
        return result<decoded_image>::err(make_error(errors::kImageFileTooLarge,
                                          "image input exceeds the file size cap", "image"));
    }
    std::span<const std::uint8_t> data(reinterpret_cast<const std::uint8_t*>(bytes.data()),
                                       bytes.size());
    const bool is_webp = data.size() >= 12 && std::memcmp(data.data(), "RIFF", 4) == 0 &&
                         std::memcmp(data.data() + 8, "WEBP", 4) == 0;
    if (is_webp) {
        auto parts = decode_webp_bytes(data, options, time_budget);
        if (!parts.has_value()) {
            return result<decoded_image>::err(parts.error());
        }
        return finish_decode(std::move(parts).value(), source_format::webp, options, time_budget);
    }
    const format_id identified = identify_format(data);
    source_format source = source_format::png;
    switch (identified) {
        case format_id::png:
            source = source_format::png;
            break;
        case format_id::jpeg:
            source = source_format::jpeg;
            break;
        case format_id::psd:
            source = source_format::psd;
            break;
        case format_id::psb:
            source = source_format::psb;
            break;
        case format_id::tiff:
            source = source_format::tiff;
            break;
        case format_id::ora:
            source = source_format::ora;
            break;
        case format_id::pdn:
            source = source_format::pdn;
            break;
        case format_id::kra:
            source = source_format::kra;
            break;
        case format_id::xcf:
            source = source_format::xcf;
            break;
        case format_id::svg:
            source = source_format::svg;
            break;
        case format_id::pdf:
            source = source_format::pdf;
            break;
        default:
            return result<decoded_image>::err(make_error(errors::kImageUnsupportedFormat,
                                              "image format is not recognised from its content", "image"));
    }
    auto parts = decode_document_bytes(data, source, options, time_budget);
    if (!parts.has_value()) {
        return result<decoded_image>::err(parts.error());
    }
    return finish_decode(std::move(parts).value(), source, options, time_budget);
}

result<decoded_image> decode(const std::filesystem::path& path, const decode_options& options) {
    std::error_code ec;
    const std::uint64_t size = std::filesystem::file_size(path, ec);
    if (ec) {
        return result<decoded_image>::err(make_error(errors::kImageDecodeFailed,
                                          "cannot stat image file: " + ec.message(), "image"));
    }
    if (size > detail::kImageMaxFileBytes) {
        return result<decoded_image>::err(make_error(errors::kImageFileTooLarge,
                                          "image file exceeds the file size cap", "image"));
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return result<decoded_image>::err(make_error(errors::kImageDecodeFailed, "cannot open image file", "image"));
    }
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    if (size > 0) {
        input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size));
        if (input.gcount() != static_cast<std::streamsize>(size)) {
            return result<decoded_image>::err(truncated("image file changed size while reading"));
        }
    }
    return decode_bytes(bytes, options);
}

}  // namespace qcore::image
