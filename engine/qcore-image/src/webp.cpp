// SPDX-License-Identifier: Proprietary
// qcore-image: WebP container decoding (RFC 9649 sections 1-2).
//
// Parses the RIFF container (simple VP8/VP8L files and extended VP8X
// files), dispatches the bitstream to the VP8 or VP8L decoder, applies
// ALPH alpha (raw or VP8L-coded, with the four alpha filters), and
// extracts ICCP, EXIF and XMP chunks as opaque payloads. Animation
// containers decode the first ANMF frame composited onto the ANIM
// background and report the true frame count. Chunk sizes that run past
// the input are kImageTruncatedFile; declared canvas dimensions pass the
// shared refuse-before-allocation gate in probe_webp() callers and again
// in the bitstream decoders.
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <utility>
#include <vector>

#include "limits.hpp"
#include "qcore/error.hpp"
#include "qcore/image/errors.hpp"
#include "webp.hpp"

namespace qcore::image::detail {
namespace {

error truncated_error() {
    return make_error(errors::kImageTruncatedFile, "WebP container ends early", "image");
}

error invalid_error(const char* message) {
    return make_error(errors::kImageDecodeFailed, message, "image");
}

std::uint32_t read_u32le(std::span<const std::uint8_t> data, std::size_t offset) {
    return static_cast<std::uint32_t>(data[offset]) |
           (static_cast<std::uint32_t>(data[offset + 1]) << 8) |
           (static_cast<std::uint32_t>(data[offset + 2]) << 16) |
           (static_cast<std::uint32_t>(data[offset + 3]) << 24);
}

std::uint32_t read_u24le(std::span<const std::uint8_t> data, std::size_t offset) {
    return static_cast<std::uint32_t>(data[offset]) |
           (static_cast<std::uint32_t>(data[offset + 1]) << 8) |
           (static_cast<std::uint32_t>(data[offset + 2]) << 16);
}

bool fourcc_equals(std::span<const std::uint8_t> data, std::size_t offset,
                   const char* fourcc) {
    return std::memcmp(data.data() + offset, fourcc, 4) == 0;
}

struct chunk {
    std::array<char, 4> fourcc{};
    std::span<const std::uint8_t> payload;
};

result<std::vector<chunk>> parse_chunks(std::span<const std::uint8_t> bytes) {
    if (bytes.size() < 12) {
        return result<std::vector<chunk>>::err(truncated_error());
    }
    if (!fourcc_equals(bytes, 0, "RIFF") || !fourcc_equals(bytes, 8, "WEBP")) {
        return result<std::vector<chunk>>::err(invalid_error("WebP RIFF header mismatch"));
    }
    const std::uint64_t riff_size = static_cast<std::uint64_t>(read_u32le(bytes, 4)) + 8;
    if (riff_size > bytes.size()) {
        return result<std::vector<chunk>>::err(truncated_error());
    }
    std::vector<chunk> chunks;
    std::size_t offset = 12;
    while (offset + 8 <= riff_size) {
        chunk item;
        std::memcpy(item.fourcc.data(), bytes.data() + offset, 4);
        const std::uint32_t size = read_u32le(bytes, offset + 4);
        const std::size_t payload_offset = offset + 8;
        if (payload_offset + size > riff_size) {
            return result<std::vector<chunk>>::err(truncated_error());
        }
        item.payload = bytes.subspan(payload_offset, size);
        chunks.push_back(item);
        offset = payload_offset + size + (size % 2);
    }
    // The loop leaves at most seven trailing bytes, which are tolerated the
    // way the reference decoder tolerates them. Landing past the end means the
    // final odd-sized chunk is missing its pad byte, which is truncation.
    if (offset > riff_size) {
        return result<std::vector<chunk>>::err(truncated_error());
    }
    return result<std::vector<chunk>>::ok(std::move(chunks));
}

bool is_chunk(const chunk& item, const char* fourcc) {
    return std::memcmp(item.fourcc.data(), fourcc, 4) == 0;
}

result<std::vector<std::uint8_t>> decode_alpha(std::span<const std::uint8_t> alph,
                                               std::uint32_t width, std::uint32_t height,
                                               const webp_limits& limits) {
    if (alph.empty()) {
        return result<std::vector<std::uint8_t>>::err(truncated_error());
    }
    const int compression = alph[0] & 0x3;
    const int filter = (alph[0] >> 2) & 0x3;
    // Preprocessing 1 (level-reduced alpha) needs no inverse transform:
    // the reduced levels are stored at full range, and reference
    // decoders only add optional dithering, which this decoder does not
    // apply. Values above 1 and nonzero reserved bits are refused, as
    // the reference decoder refuses them.
    const int preprocessing = (alph[0] >> 4) & 0x3;
    const int reserved = (alph[0] >> 6) & 0x3;
    if (preprocessing > 1 || reserved != 0) {
        return result<std::vector<std::uint8_t>>::err(
            invalid_error("WebP alpha header is invalid"));
    }
    std::vector<std::uint8_t> alpha(static_cast<std::size_t>(width) * height, 0);
    if (compression == 0) {
        if (alph.size() - 1 < alpha.size()) {
            return result<std::vector<std::uint8_t>>::err(truncated_error());
        }
        std::copy(alph.begin() + 1, alph.begin() + 1 + static_cast<std::ptrdiff_t>(alpha.size()),
                  alpha.begin());
    } else if (compression == 1) {
        auto decoded = decode_vp8l_alpha(alph.subspan(1), limits, width, height);
        if (!decoded.has_value()) {
            return result<std::vector<std::uint8_t>>::err(decoded.error());
        }
        alpha = std::move(decoded).take_value();
    } else {
        return result<std::vector<std::uint8_t>>::err(invalid_error("WebP alpha compression method unsupported"));
    }
    if (filter == 0) {
        return result<std::vector<std::uint8_t>>::ok(std::move(alpha));
    }
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::size_t index = static_cast<std::size_t>(y) * width + x;
            const int left = x == 0 ? 0 : alpha[index - 1];
            const int top = y == 0 ? 0 : alpha[index - width];
            const int top_left = (x == 0 || y == 0) ? 0 : alpha[index - width - 1];
            int predicted = 0;
            if (filter == 1) {
                predicted = left;
            } else if (filter == 2) {
                predicted = top;
            } else {
                predicted = std::clamp(left + top - top_left, 0, 255);
            }
            alpha[index] = static_cast<std::uint8_t>((alpha[index] + predicted) & 0xff);
        }
    }
    return result<std::vector<std::uint8_t>>::ok(std::move(alpha));
}

struct frame_image {
    std::vector<std::uint8_t> rgba;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    bool has_alpha = false;
};

result<frame_image> decode_frame_chunks(std::span<const chunk> chunks,
                                        const webp_limits& limits) {
    frame_image out;
    std::span<const std::uint8_t> alph;
    bool has_alph = false;
    for (const chunk& item : chunks) {
        if (is_chunk(item, "ALPH")) {
            alph = item.payload;
            has_alph = true;
        }
    }
    for (const chunk& item : chunks) {
        if (is_chunk(item, "VP8L")) {
            bool alpha_used = false;
            webp_size size{out.width, out.height};
            auto decoded = decode_vp8l(item.payload, limits, size, alpha_used);
            if (!decoded.has_value()) {
                return result<frame_image>::err(decoded.error());
            }
            out.width = size.width;
            out.height = size.height;
            out.rgba = decoded.value();
            out.has_alpha = alpha_used;
            return result<frame_image>::ok(out);
        }
        if (is_chunk(item, "VP8 ")) {
            auto decoded = decode_vp8(item.payload, limits, out.width, out.height);
            if (!decoded.has_value()) {
                return result<frame_image>::err(decoded.error());
            }
            out.rgba = decoded.value();
            if (has_alph) {
                auto alpha = decode_alpha(alph, out.width, out.height, limits);
                if (!alpha.has_value()) {
                    return result<frame_image>::err(alpha.error());
                }
                for (std::size_t i = 0; i < alpha.value().size(); ++i) {
                    out.rgba[i * 4 + 3] = (alpha.value())[i];
                }
                out.has_alpha = true;
            }
            return result<frame_image>::ok(out);
        }
    }
    return result<frame_image>::err(invalid_error("WebP frame has no VP8 or VP8L bitstream"));
}

std::vector<std::byte> to_bytes(std::span<const std::uint8_t> data) {
    std::vector<std::byte> out(data.size());
    std::memcpy(out.data(), data.data(), data.size());
    return out;
}

}  // namespace

result<webp_probe> probe_webp(std::span<const std::uint8_t> bytes) {
    auto chunks = parse_chunks(bytes);
    if (!chunks.has_value()) {
        return result<webp_probe>::err(chunks.error());
    }
    webp_probe probe;
    bool have_vp8x = false;
    for (const chunk& item : chunks.value()) {
        if (is_chunk(item, "VP8X")) {
            if (item.payload.size() < 10) {
                return result<webp_probe>::err(truncated_error());
            }
            probe.width = read_u24le(item.payload, 4) + 1;
            probe.height = read_u24le(item.payload, 7) + 1;
            have_vp8x = true;
        } else if (is_chunk(item, "ANMF")) {
            probe.frame_count += 1;
        }
    }
    if (probe.frame_count > 1) {
        probe.frame_count -= 1;
    }
    if (have_vp8x) {
        return result<webp_probe>::ok(probe);
    }
    for (const chunk& item : chunks.value()) {
        if (is_chunk(item, "VP8L")) {
            if (item.payload.size() < 5) {
                return result<webp_probe>::err(truncated_error());
            }
            const std::uint32_t bits = read_u32le(item.payload, 1);
            probe.width = (bits & 0x3fffu) + 1;
            probe.height = ((bits >> 14) & 0x3fffu) + 1;
            return result<webp_probe>::ok(probe);
        }
        if (is_chunk(item, "VP8 ")) {
            if (item.payload.size() < 10) {
                return result<webp_probe>::err(truncated_error());
            }
            probe.width = (static_cast<std::uint32_t>(item.payload[6]) |
                           (static_cast<std::uint32_t>(item.payload[7]) << 8)) &
                          0x3fffu;
            probe.height = (static_cast<std::uint32_t>(item.payload[8]) |
                            (static_cast<std::uint32_t>(item.payload[9]) << 8)) &
                           0x3fffu;
            return result<webp_probe>::ok(probe);
        }
    }
    return result<webp_probe>::err(invalid_error("WebP file has no image bitstream"));
}

result<webp_decoded> decode_webp(std::span<const std::uint8_t> bytes,
                                 const webp_limits& limits) {
    auto chunks = parse_chunks(bytes);
    if (!chunks.has_value()) {
        return result<webp_decoded>::err(chunks.error());
    }
    webp_decoded out;
    bool animated = false;
    std::uint32_t canvas_width = 0;
    std::uint32_t canvas_height = 0;
    std::array<std::uint8_t, 4> background = {0, 0, 0, 0};
    for (const chunk& item : chunks.value()) {
        if (is_chunk(item, "VP8X")) {
            if (item.payload.size() < 10) {
                return result<webp_decoded>::err(truncated_error());
            }
            animated = (item.payload[0] & 0x02) != 0;
            canvas_width = read_u24le(item.payload, 4) + 1;
            canvas_height = read_u24le(item.payload, 7) + 1;
        } else if (is_chunk(item, "ICCP")) {
            out.icc_profile = to_bytes(item.payload);
        } else if (is_chunk(item, "EXIF")) {
            out.exif = to_bytes(item.payload);
        } else if (is_chunk(item, "XMP ")) {
            out.xmp = to_bytes(item.payload);
        } else if (is_chunk(item, "ANIM")) {
            if (item.payload.size() < 6) {
                return result<webp_decoded>::err(truncated_error());
            }
            background = {item.payload[2], item.payload[1], item.payload[0], item.payload[3]};
        }
    }
    if (!animated) {
        auto frame = decode_frame_chunks(chunks.value(), limits);
        if (!frame.has_value()) {
            return result<webp_decoded>::err(frame.error());
        }
        out.width = frame.value().width;
        out.height = frame.value().height;
        out.rgba = std::move(frame.value().rgba);
        out.has_alpha = frame.value().has_alpha;
        out.frame_count = 1;
        if (canvas_width != 0 && (canvas_width != out.width || canvas_height != out.height)) {
            return result<webp_decoded>::err(invalid_error("WebP canvas dimensions mismatch"));
        }
        return result<webp_decoded>::ok(out);
    }
    auto gate = checked_decoded_bytes({canvas_width, canvas_height, 8, limits.max_dimension, limits.max_decoded_bytes});
    if (!gate.has_value()) {
        return result<webp_decoded>::err(gate.error());
    }
    out.width = canvas_width;
    out.height = canvas_height;
    out.rgba.assign(static_cast<std::size_t>(canvas_width) * canvas_height * 4, 0);
    for (std::size_t i = 0; i + 3 < out.rgba.size(); i += 4) {
        out.rgba[i + 0] = background[0];
        out.rgba[i + 1] = background[1];
        out.rgba[i + 2] = background[2];
        out.rgba[i + 3] = background[3];
    }
    bool first_frame = true;
    for (const chunk& item : chunks.value()) {
        if (!is_chunk(item, "ANMF")) {
            continue;
        }
        out.frame_count += first_frame ? 0 : 1;
        if (!first_frame) {
            continue;
        }
        first_frame = false;
        if (item.payload.size() < 16) {
            return result<webp_decoded>::err(truncated_error());
        }
        const std::uint32_t frame_x = read_u24le(item.payload, 0) * 2;
        const std::uint32_t frame_y = read_u24le(item.payload, 3) * 2;
        const std::uint32_t frame_w = read_u24le(item.payload, 6) + 1;
        const std::uint32_t frame_h = read_u24le(item.payload, 9) + 1;
        const std::uint8_t flags = item.payload[15];
        const bool blend = (flags & 0x02) == 0;
        if (frame_x + frame_w > canvas_width || frame_y + frame_h > canvas_height) {
            return result<webp_decoded>::err(invalid_error("WebP animation frame exceeds canvas"));
        }
        std::vector<chunk> sub_chunks;
        std::size_t offset = 16;
        while (offset + 8 <= item.payload.size()) {
            chunk sub;
            std::memcpy(sub.fourcc.data(), item.payload.data() + offset, 4);
            const std::uint32_t size = read_u32le(item.payload, offset + 4);
            if (offset + 8 + size > item.payload.size()) {
                return result<webp_decoded>::err(truncated_error());
            }
            sub.payload = item.payload.subspan(offset + 8, size);
            sub_chunks.push_back(sub);
            offset += 8 + size + (size % 2);
        }
        auto frame = decode_frame_chunks(sub_chunks, limits);
        if (!frame.has_value()) {
            return result<webp_decoded>::err(frame.error());
        }
        if (frame.value().width != frame_w || frame.value().height != frame_h) {
            return result<webp_decoded>::err(invalid_error("WebP animation frame dimensions mismatch"));
        }
        out.has_alpha = frame.value().has_alpha;
        for (std::uint32_t y = 0; y < frame_h; ++y) {
            for (std::uint32_t x = 0; x < frame_w; ++x) {
                const std::size_t src = (static_cast<std::size_t>(y) * frame_w + x) * 4;
                const std::size_t dst =
                    (static_cast<std::size_t>(frame_y + y) * canvas_width + frame_x + x) * 4;
                if (!blend || frame.value().rgba[src + 3] == 255) {
                    out.rgba[dst + 0] = frame.value().rgba[src + 0];
                    out.rgba[dst + 1] = frame.value().rgba[src + 1];
                    out.rgba[dst + 2] = frame.value().rgba[src + 2];
                    out.rgba[dst + 3] = frame.value().rgba[src + 3];
                } else {
                    const int alpha = frame.value().rgba[src + 3];
                    const int inv = 255 - alpha;
                    for (int channel = 0; channel < 3; ++channel) {
                        const int src_c = frame.value().rgba[src + channel];
                        const int dst_c = out.rgba[dst + channel];
                        out.rgba[dst + channel] = static_cast<std::uint8_t>(
                            (src_c * alpha + dst_c * inv + 127) / 255);
                    }
                    out.rgba[dst + 3] = static_cast<std::uint8_t>(
                        alpha + (static_cast<int>(out.rgba[dst + 3]) * inv + 127) / 255);
                }
            }
        }
    }
    if (first_frame) {
        return result<webp_decoded>::err(invalid_error("WebP animation has no frames"));
    }
    return result<webp_decoded>::ok(out);
}

}  // namespace qcore::image::detail
