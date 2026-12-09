// SPDX-License-Identifier: Proprietary
// qcore-image: VP8 lossy keyframe decoder (RFC 6386).
//
// WebP lossy stills and animation frames carry VP8 keyframes; this
// decoder implements the keyframe path in full: boolean arithmetic
// decoding, segmentation, coefficient probability updates, token
// decoding with neighbour contexts, dequantisation, the integer IDCT and
// Walsh-Hadamard transforms, intra prediction (16x16, 8x8 chroma and
// 4x4 B_PRED), and the loop filter (normal and simple, RFC 6386 section
// 15). YUV-to-RGB conversion and chroma upsampling match the reference
// decoder (libwebp) exactly: BT.601 limited-range conversion with the
// reference fixed-point coefficients and fancy (triangle) chroma
// upsampling, which the corpus hashes prove. Interframes are refused:
// WebP frames are keyframes, so an interframe bitstream is not a valid
// WebP image.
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
#include "webp_vp8_tables.hpp"

namespace qcore::image::detail {
namespace {

error truncated_error() {
    return make_error(errors::kImageTruncatedFile, "WebP lossy bitstream ends early", "image");
}

error invalid_error(const char* message) {
    return make_error(errors::kImageDecodeFailed, message, "image");
}

int clamp_int(int value, int low, int high) {
    return std::clamp(value, low, high);
}

// Boolean arithmetic decoder (RFC 6386 section 7.3).
class bool_decoder {
public:
    explicit bool_decoder(std::span<const std::uint8_t> data) : data_(data) {
        range_ = 255;
        value_ = 0;
        for (int i = 0; i < 2; ++i) {
            value_ = (value_ << 8) | next_byte();
        }
    }

    int read(int probability) {
        const int split = 1 + (((range_ - 1) * probability) >> 8);
        int bit = 0;
        if (value_ >= (split << 8)) {
            bit = 1;
            value_ -= split << 8;
            range_ -= split;
        } else {
            range_ = split;
        }
        while (range_ < 128) {

          value_ <<= 1;

          range_ <<= 1;

          if (++shift_count_ == 8) {

            shift_count_ = 0;

            value_ |= next_byte();

          }
        }
        return bit;
    }

    std::uint32_t read_literal(int bits) {
        std::uint32_t value = 0;
        for (int i = 0; i < bits; ++i) {
            value = (value << 1) | static_cast<std::uint32_t>(read(128));
        }
        return value;
    }

    int read_signed(int bits) {
        const int value = static_cast<int>(read_literal(bits));
        return read(128) != 0 ? -value : value;
    }

  bool exhausted() const { return exhausted_; }

private:
    int next_byte() {
        if (pos_ >= data_.size()) {
            // The reference decoder flags the end of the partition the first
            // time it needs a byte it cannot read, and the frame is then
            // refused as truncated. Returning zeros for the rest of the
            // stream instead would let a payload truncated at bitstream level
            // decode into a plausible but wrong image.
            exhausted_ = true;
            return 0;
        }
        return data_[pos_++];
    }

    std::span<const std::uint8_t> data_;
    std::size_t pos_ = 0;
    int range_ = 255;
    int value_ = 0;
    int shift_count_ = 0;
    bool exhausted_ = false;
};

int decode_tree(bool_decoder& decoder, const std::int8_t* tree, const std::uint8_t* probs) {
    int node = 0;
    while (true) {
        const int bit = decoder.read(probs[node >> 1]);
        // The tree holds signed bytes; convert through unsigned char so the
        // sign extension is arithmetic rather than implementation-defined.
        const int raw = static_cast<int>(static_cast<std::uint8_t>(tree[node + bit]));
        const int next = raw < 128 ? raw : raw - 256;
        if (next <= 0) {
            return -next;
        }
        node = next;
    }
}

constexpr std::array<std::int8_t, 8> kYModeTree = {-4, 2, 4, 6, -0, -1, -2, -3};
constexpr std::array<std::int8_t, 6> kUvModeTree = {-0, 2, -1, 4, -2, -3};
constexpr std::array<std::int8_t, 18> kBModeTree = {-0, 2, -1, 4, -2, 6, 8, 12, -3, 10,
                                                    -4, -5, -6, 14, -7, 16, -8, -9};
constexpr std::array<std::int8_t, 6> kSegmentTree = {2, 4, -0, -1, -2, -3};
constexpr std::array<std::int8_t, 22> kCoeffTree = {-11, 2, -0, 4, -1, 6, 8, 12, -2, 10, -3,
                                                    -4, 14, 16, -5, -6, 18, 20, -7, -8, -9, -10};

constexpr std::array<std::uint8_t, 16> kZigzag = {0, 1, 4, 8, 5, 2, 3, 6,
                                                  9, 12, 13, 10, 7, 11, 14, 15};
constexpr std::array<std::uint8_t, 16> kCoefBands = {0, 1, 2, 3, 6, 4, 5, 6,
                                                     6, 6, 6, 6, 6, 6, 6, 7};
constexpr std::array<std::uint8_t, 6> kCatBases = {5, 7, 11, 19, 35, 67};
constexpr std::array<std::array<std::uint8_t, 11>, 6> kCatProbs = {{
    {159, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {165, 145, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {173, 148, 140, 0, 0, 0, 0, 0, 0, 0, 0},
    {176, 155, 140, 135, 0, 0, 0, 0, 0, 0, 0},
    {180, 157, 141, 134, 130, 0, 0, 0, 0, 0, 0},
    {254, 254, 243, 230, 196, 177, 153, 140, 133, 130, 129},
}};

struct frame_header {
    bool seg_enabled = false;
    bool seg_update_map = false;
    bool seg_absolute = false;
    std::array<int, 4> seg_quant{};
    std::array<int, 4> seg_lf{};
    std::array<std::uint8_t, 3> seg_probs{255, 255, 255};
    int filter_type = 0;
    int filter_level = 0;
    int sharpness = 0;
    bool lf_delta_enabled = false;
    std::array<int, 4> ref_deltas{};
    std::array<int, 4> mode_deltas{};
    int num_token_partitions = 1;
    int base_qindex = 0;
    int y1_dc_delta = 0;
    int y2_dc_delta = 0;
    int y2_ac_delta = 0;
    int uv_dc_delta = 0;
    int uv_ac_delta = 0;
    bool mb_no_coeff_skip = false;
    int prob_skip_false = 0;
    std::array<std::uint8_t, 1056> coeff_probs{};
};

int read_delta_q(bool_decoder& decoder) {
    if (decoder.read(128) == 0) {
        return 0;
    }
    const int magnitude = static_cast<int>(decoder.read_literal(4));
    return decoder.read(128) != 0 ? -magnitude : magnitude;
}

int read_lf_delta(bool_decoder& decoder) {
    if (decoder.read(128) == 0) {
        return 0;
    }
    const int magnitude = static_cast<int>(decoder.read_literal(6));
    return decoder.read(128) != 0 ? -magnitude : magnitude;
}

result<frame_header> parse_frame_header(bool_decoder& decoder) {
    frame_header header;
    decoder.read_literal(1);  // color space (0 = YCbCr)
    decoder.read_literal(1);  // clamping type
    header.seg_enabled = decoder.read(128) != 0;
    if (header.seg_enabled) {
        header.seg_update_map = decoder.read(128) != 0;
        const bool update_data = decoder.read(128) != 0;
        if (update_data) {
            header.seg_absolute = decoder.read(128) != 0;
            for (int i = 0; i < 4; ++i) {
                if (decoder.read(128) != 0) {
                    const int magnitude = static_cast<int>(decoder.read_literal(7));
                    header.seg_quant[static_cast<std::size_t>(i)] =
                        decoder.read(128) != 0 ? -magnitude : magnitude;
                }
            }
            for (int i = 0; i < 4; ++i) {
                if (decoder.read(128) != 0) {
                    const int magnitude = static_cast<int>(decoder.read_literal(6));
                    header.seg_lf[static_cast<std::size_t>(i)] =
                        decoder.read(128) != 0 ? -magnitude : magnitude;
                }
            }
        }
        if (header.seg_update_map) {
            for (int i = 0; i < 3; ++i) {
                if (decoder.read(128) != 0) {
                    header.seg_probs[static_cast<std::size_t>(i)] =
                        static_cast<std::uint8_t>(decoder.read_literal(8));
                }
            }
        }
    }
    header.filter_type = static_cast<int>(decoder.read_literal(1));
    header.filter_level = static_cast<int>(decoder.read_literal(6));
    header.sharpness = static_cast<int>(decoder.read_literal(3));
    header.lf_delta_enabled = decoder.read(128) != 0;
    if (header.lf_delta_enabled) {
        const bool update = decoder.read(128) != 0;
        if (update) {
            for (int i = 0; i < 4; ++i) {
                header.ref_deltas[static_cast<std::size_t>(i)] = read_lf_delta(decoder);
            }
            for (int i = 0; i < 4; ++i) {
                header.mode_deltas[static_cast<std::size_t>(i)] = read_lf_delta(decoder);
            }
        }
    }
    header.num_token_partitions = 1 << static_cast<int>(decoder.read_literal(2));
    header.base_qindex = static_cast<int>(decoder.read_literal(7));
    header.y1_dc_delta = read_delta_q(decoder);
    header.y2_dc_delta = read_delta_q(decoder);
    header.y2_ac_delta = read_delta_q(decoder);
    header.uv_dc_delta = read_delta_q(decoder);
    header.uv_ac_delta = read_delta_q(decoder);
    decoder.read(128);  // refresh_entropy_probs (keyframe resets anyway)
    header.coeff_probs = vp8::kDefaultCoeffProbs;
    for (int type = 0; type < 4; ++type) {
        for (int band = 0; band < 8; ++band) {
            for (int ctx = 0; ctx < 3; ++ctx) {
                for (int node = 0; node < 11; ++node) {
                    const std::size_t index =
                        ((static_cast<std::size_t>(type) * 8 + band) * 3 + ctx) * 11 + node;
                    if (decoder.read(vp8::kCoeffUpdateProbs[index]) != 0) {
                        header.coeff_probs[index] =
                            static_cast<std::uint8_t>(decoder.read_literal(8));
                    }
                }
            }
        }
    }
  header.mb_no_coeff_skip = decoder.read(128) != 0;
    if (header.mb_no_coeff_skip) {
        header.prob_skip_false = static_cast<int>(decoder.read_literal(8));
    }
    if (decoder.exhausted()) {
        return result<frame_header>::err(truncated_error());
    }
    return result<frame_header>::ok(header);
}

struct quantizers {
    int y1_dc = 0;
    int y1_ac = 0;
    int y2_dc = 0;
    int y2_ac = 0;
    int uv_dc = 0;
    int uv_ac = 0;
};

quantizers make_quantizers(const frame_header& header, int segment) {
    int qindex = header.base_qindex;
    if (header.seg_enabled) {
        const int feature = header.seg_quant[static_cast<std::size_t>(segment)];
        qindex = header.seg_absolute ? feature : qindex + feature;
    }
    qindex = clamp_int(qindex, 0, 127);
    const auto dc_q = [](int q) {
        return static_cast<int>(vp8::kDcQLookup[static_cast<std::size_t>(clamp_int(q, 0, 127))]);
    };
    const auto ac_q = [](int q) {
        return static_cast<int>(vp8::kAcQLookup[static_cast<std::size_t>(clamp_int(q, 0, 127))]);
    };
    quantizers out;
    out.y1_dc = dc_q(qindex + header.y1_dc_delta);
    out.y1_ac = ac_q(qindex);
    out.y2_dc = dc_q(qindex + header.y2_dc_delta) * 2;
    out.y2_ac = std::max(8, ac_q(qindex + header.y2_ac_delta) * 155 / 100);
    out.uv_dc = dc_q(qindex + header.uv_dc_delta);
    out.uv_ac = ac_q(qindex + header.uv_ac_delta);
    return out;
}

// The segment index and the luma mode are both small integers that select a
// filter delta; grouping them stops the two from being passed in the wrong
// order.
struct segment_mode {
    int segment = 0;
    int y_mode = 0;
};

int mb_filter_level(const frame_header& header, segment_mode mode) {
    const int segment = mode.segment;
    const int y_mode = mode.y_mode;
    int level = header.filter_level;
    if (header.seg_enabled) {
        const int feature = header.seg_lf[static_cast<std::size_t>(segment)];
        level = header.seg_absolute ? feature : level + feature;
    }
    if (header.lf_delta_enabled) {
        level += header.ref_deltas[0];
        level += y_mode == 4 ? header.mode_deltas[0] : 0;
    }
    return clamp_int(level, 0, 63);
}

int decode_token(bool_decoder& decoder, const std::uint8_t* probs, bool skip_eob_branch) {
    int node = skip_eob_branch ? 2 : 0;
    while (true) {
        const int bit = decoder.read(probs[node >> 1]);
        const int raw =
            static_cast<int>(static_cast<std::uint8_t>(kCoeffTree[(static_cast<std::size_t>(node) + static_cast<std::size_t>(bit))]));
        const int next = raw < 128 ? raw : raw - 256;
        if (next <= 0) {
            return -next;
        }
        node = next;
    }
}

int token_value(bool_decoder& decoder, int token) {
    if (token < 5) {
        return token;
    }
    const auto& probs = kCatProbs[static_cast<std::size_t>(token - 5)];
    int value = 0;
    for (const std::uint8_t prob : probs) {
        if (prob == 0) {
            break;
        }
        value = (value << 1) | decoder.read(prob);
    }
    return kCatBases[static_cast<std::size_t>(token - 5)] + value;
}

struct block_result {
    std::array<std::int16_t, 16> coeffs{};
    bool nonzero = false;
};

// The block type, its coefficient context and the two quantisers used for
// it. Grouped because they are four small integers in a row.
struct block_quant {
    int type = 0;
    int context = 0;
    int dc = 0;
    int ac = 0;
};

block_result decode_block(bool_decoder& decoder, const frame_header& header, block_quant quant,
                          bool has_dc) {
    const int type = quant.type;
    const int context = quant.context;
    const int dc_quant = quant.dc;
    const int ac_quant = quant.ac;
    block_result out;
    out.coeffs.fill(0);
    int ctx = context;
    bool prev_zero = false;
    const int first = has_dc ? 0 : 1;
    for (int n = first; n < 16; ++n) {
        const int band = kCoefBands[static_cast<std::size_t>(n)];
        const std::size_t index = ((static_cast<std::size_t>(type) * 8 + band) * 3 + ctx) * 11;
        const int token = decode_token(decoder, &header.coeff_probs[index], prev_zero);
        if (token == 11) {
            break;
        }
        if (token == 0) {
            ctx = 0;
            prev_zero = true;
            continue;
        }
        const int magnitude = token_value(decoder, token);
        const int sign = decoder.read(128);
        const int value = sign != 0 ? -magnitude : magnitude;
        const int position = kZigzag[static_cast<std::size_t>(n)];
        // The dequantised value is stored in an int16, and a hand-built stream
        // can make value * quantiser leave that range (a category 6 token is up
        // to 2114, a quantiser up to 314). The reference decoder does the same
        // narrowing: libwebp 1.6.0 src/dec/vp8_dec.c lines 476 and 506 assign
        // `VP8GetSigned(...) * dq[n > 0]` to an int16_t, which keeps the low
        // 16 bits. Matching that is the requirement, so the wrap is spelled
        // out here rather than left to a cast. Saturating or widening would
        // decode such a stream to different pixels than libwebp does; the
        // fixture forged_dequant_overflow.webp pins the agreement.
        const int product = value * (position == 0 ? dc_quant : ac_quant);
        out.coeffs[static_cast<std::size_t>(position)] = static_cast<std::int16_t>(
            static_cast<std::uint16_t>(static_cast<std::uint32_t>(product) & 0xFFFFU));
        out.nonzero = true;
        ctx = token == 1 ? 1 : 2;
        prev_zero = false;
    }
    return out;
}

void idct4x4(const std::int16_t* in, std::int16_t* out) {
    constexpr int kSin = 35468;
    constexpr int kCos = 20091;
    std::array<int, 16> tmp{};
  for (int i = 0; i < 4; ++i) {
        const int a1 = in[i] + in[8 + i];
        const int b1 = in[i] - in[8 + i];
        const int c1 = ((in[4 + i] * kSin) >> 16) - (in[12 + i] + ((in[12 + i] * kCos) >> 16));
        const int d1 = (in[4 + i] + ((in[4 + i] * kCos) >> 16)) + ((in[12 + i] * kSin) >> 16);
    tmp[static_cast<std::size_t>(i)] = a1 + d1;
        tmp[(12 + static_cast<std::size_t>(i))] = a1 - d1;
        tmp[(4 + static_cast<std::size_t>(i))] = b1 + c1;
        tmp[(8 + static_cast<std::size_t>(i))] = b1 - c1;
    }
  // The first pass leaves values far above the int16 input range (a
  // dequantized coefficient pair can reach ~126000), so the products below
  // overflow a 32-bit int. They are computed in int64_t and shifted there;
  // the result is the same number the 32-bit path produces whenever that path
  // does not overflow, so no pixel changes except where it was undefined.
  for (int i = 0; i < 16; i += 4) {
        const auto row = static_cast<std::size_t>(i);
        const std::int64_t a1 = static_cast<std::int64_t>(tmp[row]) + tmp[row + 2U];
        const std::int64_t b1 = static_cast<std::int64_t>(tmp[row]) - tmp[row + 2U];
        const std::int64_t c1 = ((static_cast<std::int64_t>(tmp[row + 1U]) * kSin) >> 16) -
                                (tmp[row + 3U] +
                                 ((static_cast<std::int64_t>(tmp[row + 3U]) * kCos) >> 16));
        const std::int64_t d1 = (tmp[row + 1U] +
                                 ((static_cast<std::int64_t>(tmp[row + 1U]) * kCos) >> 16)) +
                                ((static_cast<std::int64_t>(tmp[row + 3U]) * kSin) >> 16);
        out[i] = static_cast<std::int16_t>((a1 + d1 + 4) >> 3);
        out[i + 3] = static_cast<std::int16_t>((a1 - d1 + 4) >> 3);
        out[i + 1] = static_cast<std::int16_t>((b1 + c1 + 4) >> 3);
        out[i + 2] = static_cast<std::int16_t>((b1 - c1 + 4) >> 3);
    }

}

void walsh4x4(const std::int16_t* in, std::int16_t* out) {
    std::array<int, 16> tmp{};
    for (int i = 0; i < 4; ++i) {
        const int a1 = in[i] + in[12 + i];
        const int b1 = in[4 + i] + in[8 + i];
        const int c1 = in[4 + i] - in[8 + i];
        const int d1 = in[i] - in[12 + i];
        tmp[static_cast<std::size_t>(i)] = a1 + b1;
        tmp[(4 + static_cast<std::size_t>(i))] = c1 + d1;
        tmp[(8 + static_cast<std::size_t>(i))] = a1 - b1;
        tmp[(12 + static_cast<std::size_t>(i))] = d1 - c1;
    }
    for (int i = 0; i < 16; i += 4) {
        const int a1 = tmp[static_cast<std::size_t>(i)] + tmp[(static_cast<std::size_t>(i) + 3)];
        const int b1 = tmp[(static_cast<std::size_t>(i) + 1)] + tmp[(static_cast<std::size_t>(i) + 2)];
        const int c1 = tmp[(static_cast<std::size_t>(i) + 1)] - tmp[(static_cast<std::size_t>(i) + 2)];
        const int d1 = tmp[static_cast<std::size_t>(i)] - tmp[(static_cast<std::size_t>(i) + 3)];
        out[i] = static_cast<std::int16_t>((a1 + b1 + 3) >> 3);
        out[i + 1] = static_cast<std::int16_t>((c1 + d1 + 3) >> 3);
        out[i + 2] = static_cast<std::int16_t>((a1 - b1 + 3) >> 3);
        out[i + 3] = static_cast<std::int16_t>((d1 - c1 + 3) >> 3);
    }
}

std::uint8_t clip_pixel(int value) {
    return static_cast<std::uint8_t>(clamp_int(value, 0, 255));
}

void add_residual(std::uint8_t* dst, int stride, const std::int16_t* residual) {
    for (int y = 0; y < 4; ++y) {
        for (int x = 0; x < 4; ++x) {
            dst[y * stride + x] =
                clip_pixel(dst[y * stride + x] + residual[y * 4 + x]);
        }
    }
}

int avg2(int a, int b) {
    return (a + b + 1) >> 1;
}

int avg3(int a, int b, int c) {
    return (a + 2 * b + c + 2) >> 2;
}

// Neighbourhood for one 4x4 B_PRED block: top[0..7] above (top[4..7] are
// the above-right pixels), left[0..3], top_left. Edge fills follow VP8:
// unavailable above pixels are 127, unavailable left pixels are 129.
struct b_neighbors {
    std::array<int, 8> top{};
    std::array<int, 4> left{};
    int top_left = 127;
    bool has_top = false;
    bool has_left = false;
};

void predict_b_block(int mode, const b_neighbors& n, std::uint8_t* dst, int stride) {
    // Neighbour naming follows RFC 6386 section 12.3: tl is the top-left
    // pixel, t0..t7 are top[0..7] (t4..t7 are the above-right pixels) and
    // l0..l3 are left[0..3]. put(px, py, v) writes dst[py * stride + px].
    const int tl = n.top_left;
    const int t0 = n.top[0];
    const int t1 = n.top[1];
    const int t2 = n.top[2];
    const int t3 = n.top[3];
    const int t4 = n.top[4];
    const int t5 = n.top[5];
    const int t6 = n.top[6];
    const int t7 = n.top[7];
    const int l0 = n.left[0];
    const int l1 = n.left[1];
    const int l2 = n.left[2];
    const int l3 = n.left[3];
    auto put = [&](int px, int py, int value) {
        dst[static_cast<std::size_t>(py * stride + px)] = static_cast<std::uint8_t>(value);
    };
    auto fill = [&](int value) {
        for (int py = 0; py < 4; ++py) {
            for (int px = 0; px < 4; ++px) {
                put(px, py, value);
            }
        }
    };
    switch (mode) {
    case 0: {  // B_DC: all eight neighbours, border fills included
        fill((4 + t0 + t1 + t2 + t3 + l0 + l1 + l2 + l3) >> 3);
        break;
    }
    case 1:  // B_TM
        for (int py = 0; py < 4; ++py) {
            for (int px = 0; px < 4; ++px) {
                put(px, py, std::clamp(n.left[static_cast<std::size_t>(py)] + n.top[static_cast<std::size_t>(px)] - tl, 0, 255));
            }
        }
        break;
    case 2: {  // B_VE
        const int v0 = avg3(tl, t0, t1);
        const int v1 = avg3(t0, t1, t2);
        const int v2 = avg3(t1, t2, t3);
        const int v3 = avg3(t2, t3, t4);
        for (int py = 0; py < 4; ++py) {
            put(0, py, v0);
            put(1, py, v1);
            put(2, py, v2);
            put(3, py, v3);
        }
        break;
    }
    case 3: {  // B_HE
        const int v0 = avg3(tl, l0, l1);
        const int v1 = avg3(l0, l1, l2);
        const int v2 = avg3(l1, l2, l3);
        const int v3 = avg3(l2, l3, l3);
        for (int px = 0; px < 4; ++px) {
            put(px, 0, v0);
            put(px, 1, v1);
            put(px, 2, v2);
            put(px, 3, v3);
        }
        break;
    }
    case 6:  // B_LD
        put(0, 0, avg3(t0, t1, t2));
        put(1, 0, avg3(t1, t2, t3));
        put(0, 1, avg3(t1, t2, t3));
        put(2, 0, avg3(t2, t3, t4));
        put(1, 1, avg3(t2, t3, t4));
        put(0, 2, avg3(t2, t3, t4));
        put(3, 0, avg3(t3, t4, t5));
        put(2, 1, avg3(t3, t4, t5));
        put(1, 2, avg3(t3, t4, t5));
        put(0, 3, avg3(t3, t4, t5));
        put(3, 1, avg3(t4, t5, t6));
        put(2, 2, avg3(t4, t5, t6));
        put(1, 3, avg3(t4, t5, t6));
        put(3, 2, avg3(t5, t6, t7));
        put(2, 3, avg3(t5, t6, t7));
        put(3, 3, avg3(t6, t7, t7));
        break;
    case 4:  // B_RD
        put(0, 3, avg3(l1, l2, l3));
        put(1, 3, avg3(l0, l1, l2));
        put(0, 2, avg3(l0, l1, l2));
        put(2, 3, avg3(tl, l0, l1));
        put(1, 2, avg3(tl, l0, l1));
        put(0, 1, avg3(tl, l0, l1));
        put(3, 3, avg3(t0, tl, l0));
        put(2, 2, avg3(t0, tl, l0));
        put(1, 1, avg3(t0, tl, l0));
        put(0, 0, avg3(t0, tl, l0));
        put(3, 2, avg3(t1, t0, tl));
        put(2, 1, avg3(t1, t0, tl));
        put(1, 0, avg3(t1, t0, tl));
        put(3, 1, avg3(t2, t1, t0));
        put(2, 0, avg3(t2, t1, t0));
        put(3, 0, avg3(t3, t2, t1));
        break;
    case 5:  // B_VR
        put(0, 0, avg2(tl, t0));
        put(1, 2, avg2(tl, t0));
        put(1, 0, avg2(t0, t1));
        put(2, 2, avg2(t0, t1));
        put(2, 0, avg2(t1, t2));
        put(3, 2, avg2(t1, t2));
        put(3, 0, avg2(t2, t3));
        put(0, 3, avg3(l2, l1, l0));
        put(0, 2, avg3(l1, l0, tl));
        put(0, 1, avg3(l0, tl, t0));
        put(1, 3, avg3(l0, tl, t0));
        put(1, 1, avg3(tl, t0, t1));
        put(2, 3, avg3(tl, t0, t1));
        put(2, 1, avg3(t0, t1, t2));
        put(3, 3, avg3(t0, t1, t2));
        put(3, 1, avg3(t1, t2, t3));
        break;
    case 7:  // B_VL
        put(0, 0, avg2(t0, t1));
        put(1, 0, avg2(t1, t2));
        put(0, 2, avg2(t1, t2));
        put(2, 0, avg2(t2, t3));
        put(1, 2, avg2(t2, t3));
        put(3, 0, avg2(t3, t4));
        put(2, 2, avg2(t3, t4));
        put(0, 1, avg3(t0, t1, t2));
        put(1, 1, avg3(t1, t2, t3));
        put(0, 3, avg3(t1, t2, t3));
        put(2, 1, avg3(t2, t3, t4));
        put(1, 3, avg3(t2, t3, t4));
        put(3, 1, avg3(t3, t4, t5));
        put(2, 3, avg3(t3, t4, t5));
        put(3, 2, avg3(t4, t5, t6));
        put(3, 3, avg3(t5, t6, t7));
        break;
    case 8:  // B_HD
        put(0, 0, avg2(l0, tl));
        put(2, 1, avg2(l0, tl));
        put(0, 1, avg2(l1, l0));
        put(2, 2, avg2(l1, l0));
        put(0, 2, avg2(l2, l1));
        put(2, 3, avg2(l2, l1));
        put(0, 3, avg2(l3, l2));
        put(3, 0, avg3(t0, t1, t2));
        put(2, 0, avg3(tl, t0, t1));
        put(1, 0, avg3(l0, tl, t0));
        put(3, 1, avg3(l0, tl, t0));
        put(1, 1, avg3(l1, l0, tl));
        put(3, 2, avg3(l1, l0, tl));
        put(1, 2, avg3(l2, l1, l0));
        put(3, 3, avg3(l2, l1, l0));
        put(1, 3, avg3(l3, l2, l1));
        break;
    case 9:  // B_HU
        put(0, 0, avg2(l0, l1));
        put(2, 0, avg2(l1, l2));
        put(0, 1, avg2(l1, l2));
        put(2, 1, avg2(l2, l3));
        put(0, 2, avg2(l2, l3));
        put(1, 0, avg3(l0, l1, l2));
        put(3, 0, avg3(l1, l2, l3));
        put(1, 1, avg3(l1, l2, l3));
        put(3, 1, avg3(l2, l3, l3));
        put(1, 2, avg3(l2, l3, l3));
        put(3, 2, l3);
        put(2, 2, l3);
        put(0, 3, l3);
        put(1, 3, l3);
        put(2, 3, l3);
        put(3, 3, l3);
        break;
    default:
        fill(128);
        break;
    }
}

struct mb_info {
    int segment = 0;
    bool skip = false;
    bool has_coeffs = false;
    int y_mode = 0;
    int uv_mode = 0;
    std::array<int, 16> b_modes{};
};

int b_mode_context_value(int y_mode) {
    switch (y_mode) {
        case 0:
            return 0;  // DC_PRED -> B_DC_PRED
        case 1:
            return 2;  // V_PRED -> B_VE_PRED
        case 2:
            return 3;  // H_PRED -> B_HE_PRED
        default:
            return 1;  // TM_PRED -> B_TM_PRED
    }
}

struct frame_planes {
    std::vector<std::uint8_t> y;
    std::vector<std::uint8_t> u;
    std::vector<std::uint8_t> v;
    int y_stride = 0;
    int uv_stride = 0;
};

void predict_16x16(int mode, const frame_planes& planes, int mb_x, int mb_y,
                   std::uint8_t* dst) {
    const int stride = planes.y_stride;
    const int x0 = mb_x * 16;
    const int y0 = mb_y * 16;
    std::array<int, 16> top{};
    std::array<int, 16> left{};
    top.fill(127);
    left.fill(129);
    if (mb_y > 0) {
        for (int i = 0; i < 16; ++i) {
            top[static_cast<std::size_t>(i)] =
                planes.y[static_cast<std::size_t>(y0 - 1) * stride + x0 + i];
        }
    }
    if (mb_x > 0) {
        for (int i = 0; i < 16; ++i) {
            left[static_cast<std::size_t>(i)] =
                planes.y[static_cast<std::size_t>(y0 + i) * stride + x0 - 1];
        }
    }
    const int top_left =
        (mb_x > 0 && mb_y > 0)
            ? planes.y[static_cast<std::size_t>(y0 - 1) * stride + x0 - 1]
            : (mb_y > 0 ? 129 : 127);
    if (mode == 0) {
        int sum_top = 0;
        int sum_left = 0;
        for (int x = 0; x < 16; ++x) {
          sum_top += top[x];
          sum_left += left[x];
        }
        int dc = 128;
        if ((mb_y > 0) && (mb_x > 0)) {
          dc = (sum_top + sum_left + 16) >> 5;
        } else if ((mb_y > 0)) {
          dc = (sum_top + 8) >> 4;
        } else if ((mb_x > 0)) {
          dc = (sum_left + 8) >> 4;
        }
        for (int y = 0; y < 16; ++y) {
            std::memset(dst + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride), dc, 16);
        }
    } else if (mode == 1) {
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                dst[y * stride + x] = clip_pixel(top[static_cast<std::size_t>(x)]);
            }
        }
    } else if (mode == 2) {
        for (int y = 0; y < 16; ++y) {
            std::memset(dst + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride),
                    left[static_cast<std::size_t>(y)], 16);
        }
    } else if (mode == 3) {
        for (int y = 0; y < 16; ++y) {
            for (int x = 0; x < 16; ++x) {
                dst[y * stride + x] = clip_pixel(left[static_cast<std::size_t>(y)] +
                                                 top[static_cast<std::size_t>(x)] - top_left);
            }
        }
    }
}

void predict_8x8(int mode, const std::vector<std::uint8_t>& plane, int stride, int mb_x,
                 int mb_y, std::uint8_t* dst) {
    const int x0 = mb_x * 8;
    const int y0 = mb_y * 8;
    std::array<int, 8> top{};
    std::array<int, 8> left{};
    top.fill(127);
    left.fill(129);
    if (mb_y > 0) {
        for (int i = 0; i < 8; ++i) {
            top[static_cast<std::size_t>(i)] =
                plane[static_cast<std::size_t>(y0 - 1) * stride + x0 + i];
        }
    }
    if (mb_x > 0) {
        for (int i = 0; i < 8; ++i) {
            left[static_cast<std::size_t>(i)] =
                plane[static_cast<std::size_t>(y0 + i) * stride + x0 - 1];
        }
    }
    const int top_left =
        (mb_x > 0 && mb_y > 0) ? plane[static_cast<std::size_t>(y0 - 1) * stride + x0 - 1] : (mb_y > 0 ? 129 : 127);
    if (mode == 0) {
        int sum_top = 0;
        int sum_left = 0;
        for (int x = 0; x < 8; ++x) {
          sum_top += top[x];
          sum_left += left[x];
        }
        int dc = 128;
        if ((mb_y > 0) && (mb_x > 0)) {
          dc = (sum_top + sum_left + 8) >> 4;
        } else if ((mb_y > 0)) {
          dc = (sum_top + 4) >> 3;
        } else if ((mb_x > 0)) {
          dc = (sum_left + 4) >> 3;
        }
        for (int y = 0; y < 8; ++y) {
            std::memset(dst + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride), dc, 8);
        }
    } else if (mode == 1) {
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 8; ++x) {
                dst[y * stride + x] = clip_pixel(top[static_cast<std::size_t>(x)]);
            }
        }
    } else if (mode == 2) {
        for (int y = 0; y < 8; ++y) {
            std::memset(dst + static_cast<std::size_t>(y) * static_cast<std::size_t>(stride),
                    left[static_cast<std::size_t>(y)], 8);
        }
    } else if (mode == 3) {
        for (int y = 0; y < 8; ++y) {
            for (int x = 0; x < 8; ++x) {
                dst[y * stride + x] = clip_pixel(left[static_cast<std::size_t>(y)] +
                                                 top[static_cast<std::size_t>(x)] - top_left);
            }
        }
    }
}

// One 4x4 block inside the frame: which macroblock, how wide the frame is in
// macroblocks, and which block inside the macroblock.
struct block_pos {
    int mb_x = 0;
    int mb_y = 0;
    int mb_w = 0;
    int bx = 0;
    int by = 0;
};

b_neighbors gather_b_neighbors(const frame_planes& planes, block_pos pos) {
    const int mb_x = pos.mb_x;
    const int mb_y = pos.mb_y;
    const int mb_w = pos.mb_w;
    const int bx = pos.bx;
    const int by = pos.by;
    b_neighbors n;
    const int stride = planes.y_stride;
    const int x0 = mb_x * 16 + bx * 4;
    const int y0 = mb_y * 16 + by * 4;
    n.has_top = by > 0 || mb_y > 0;
    n.has_left = bx > 0 || mb_x > 0;
    n.top.fill(127);
    n.left.fill(129);
    n.top_left = 127;
    if (n.has_top) {
        for (int i = 0; i < 4; ++i) {
            n.top[static_cast<std::size_t>(i)] =
                planes.y[static_cast<std::size_t>(y0 - 1) * stride + x0 + i];
        }
        if (bx < 3) {
            for (int i = 0; i < 4; ++i) {
                n.top[(4 + static_cast<std::size_t>(i))] =
                    planes.y[static_cast<std::size_t>(y0 - 1) * stride + x0 + 4 + i];
            }
        } else if (mb_y > 0) {
            // Rightmost block of the macroblock: the four pixels above it in
            // the block row above are the pixels above the macroblock itself,
            // which are decoded, so the reference decoder uses those four for
            // every block row of the rightmost block. On the right frame
            // border there is no macroblock to the right, so it uses the
            // macroblock's own last top pixel four times.
            const std::size_t top_row = static_cast<std::size_t>(mb_y * 16 - 1) * stride;
            if (mb_x + 1 < mb_w) {
                for (int i = 0; i < 4; ++i) {
                    n.top[(4 + static_cast<std::size_t>(i))] =
                        planes.y[top_row + static_cast<std::size_t>(mb_x * 16 + 16 + i)];
                }
            } else {
                const std::uint8_t last_top =
                    planes.y[top_row + static_cast<std::size_t>(mb_x * 16 + 15)];
                for (int i = 0; i < 4; ++i) {
                    n.top[(4 + static_cast<std::size_t>(i))] = last_top;
                }
            }
        } else {
            // Top macroblock row: the above-right pixels do not exist.
            for (int i = 0; i < 4; ++i) {
                n.top[(4 + static_cast<std::size_t>(i))] = 127;
            }
        }
    }
    if (n.has_left) {
        for (int i = 0; i < 4; ++i) {
            n.left[static_cast<std::size_t>(i)] =
                planes.y[static_cast<std::size_t>(y0 + i) * stride + x0 - 1];
        }
    }
    if (n.has_top && bx == 0 && mb_x == 0 && !n.has_left) {
        // Frame left edge: the pixel above-left is the left border (129).
        n.top_left = 129;
    } else if (n.has_top) {
        n.top_left = planes.y[static_cast<std::size_t>(y0 - 1) * stride + x0 - 1];
    }
    return n;
}

struct filter_params {
    int interior_limit = 0;
    int mbedge_limit = 0;
    int sub_bedge_limit = 0;
    int hev_threshold = 0;
};

filter_params make_filter_params(int level, const frame_header& header) {
    const int sharpness = header.sharpness;
    filter_params params;
    int interior = level;
    if (sharpness != 0) {
        interior >>= sharpness > 4 ? 2 : 1;
        if (interior > 9 - sharpness) {
            interior = 9 - sharpness;
        }
    }
    if (interior < 1) {
        interior = 1;
    }
    params.interior_limit = interior;
    params.mbedge_limit = (level + 2) * 2 + interior;
    params.sub_bedge_limit = level * 2 + interior;
    params.hev_threshold = (level >= 15 ? 1 : 0) + (level >= 40 ? 1 : 0);
    return params;
}

int clamp_signed(int value) {
    return clamp_int(value, -128, 127);
}

bool need_filter(const std::array<int, 8>& p, const filter_params& params, int edge_limit) {
    const int interior = params.interior_limit;
    if (std::abs(p[0] - p[1]) > interior || std::abs(p[1] - p[2]) > interior ||
        std::abs(p[2] - p[3]) > interior || std::abs(p[4] - p[5]) > interior ||
        std::abs(p[5] - p[6]) > interior || std::abs(p[6] - p[7]) > interior) {
        return false;
    }
    return std::abs(p[3] - p[4]) * 2 + std::abs(p[2] - p[5]) / 2 <= edge_limit;
}

bool high_edge_variance(const std::array<int, 8>& p, const filter_params& params) {
    return std::abs(p[2] - p[3]) > params.hev_threshold ||
           std::abs(p[4] - p[5]) > params.hev_threshold;
}

void common_adjust(std::array<int, 8>& p) {
    const int a = 3 * (p[4] - p[3]) + clamp_signed(p[2] - p[5]);
    const int a1 = clamp_int((a + 4) >> 3, -16, 15);
    const int a2 = clamp_int((a + 3) >> 3, -16, 15);
        p[4] = clamp_int(p[4] - a1, 0, 255);
    p[3] = clamp_int(p[3] + a2, 0, 255);
}

void mb_adjust(std::array<int, 8>& p) {
    const int w = clamp_signed(clamp_signed(p[2] - p[5]) + 3 * (p[4] - p[3]));
    p[4] = clamp_int(p[4] - clamp_signed((27 * w + 63) >> 7), 0, 255);
    p[3] = clamp_int(p[3] + clamp_signed((27 * w + 63) >> 7), 0, 255);
    p[5] = clamp_int(p[5] - clamp_signed((18 * w + 63) >> 7), 0, 255);
    p[2] = clamp_int(p[2] + clamp_signed((18 * w + 63) >> 7), 0, 255);
    p[6] = clamp_int(p[6] - clamp_signed((9 * w + 63) >> 7), 0, 255);
    p[1] = clamp_int(p[1] + clamp_signed((9 * w + 63) >> 7), 0, 255);
}

void subblock_adjust(std::array<int, 8>& p) {
    const int a = 3 * (p[4] - p[3]);
    const int a1 = clamp_int((a + 4) >> 3, -16, 15);
    const int a2 = clamp_int((a + 3) >> 3, -16, 15);
    const int a3 = (a1 + 1) >> 1;
    p[4] = clamp_int(p[4] - a1, 0, 255);
    p[3] = clamp_int(p[3] + a2, 0, 255);
    p[5] = clamp_int(p[5] - a3, 0, 255);
    p[2] = clamp_int(p[2] + a3, 0, 255);}

// Filter one vertical edge: pixels p[0..7] are columns x-4..x+3 for each
// row in [y, y+count). mb_edge selects the macroblock-edge kernel.
// One filter edge: the plane stride, the top-left sample of the edge and the
// number of samples along it.
struct edge_span {
    int stride = 0;
    int x = 0;
    int y = 0;
    int count = 0;
};

void filter_vertical_edge(std::vector<std::uint8_t>& plane, edge_span span,
                          const filter_params& params, bool mb_edge) {
    const int stride = span.stride;
    const int x = span.x;
    const int y = span.y;
    const int count = span.count;
    const int edge_limit = mb_edge ? params.mbedge_limit : params.sub_bedge_limit;
    for (int row = 0; row < count; ++row) {
        std::uint8_t* base = &plane[static_cast<std::size_t>(y + row) * stride + x - 4];
        std::array<int, 8> p{};
        for (int i = 0; i < 8; ++i) {
            p[static_cast<std::size_t>(i)] = base[i];
        }
        if (!need_filter(p, params, edge_limit)) {
            continue;
        }
        if (high_edge_variance(p, params)) {
            common_adjust(p);
        } else if (mb_edge) {
            mb_adjust(p);
        } else {
            subblock_adjust(p);
        }
        for (int i = 0; i < 8; ++i) {
            base[i] = static_cast<std::uint8_t>(p[static_cast<std::size_t>(i)]);
        }
    }
}

void filter_horizontal_edge(std::vector<std::uint8_t>& plane, edge_span span,
                            const filter_params& params, bool mb_edge) {
    const int stride = span.stride;
    const int x = span.x;
    const int y = span.y;
    const int count = span.count;
    const int edge_limit = mb_edge ? params.mbedge_limit : params.sub_bedge_limit;
    for (int col = 0; col < count; ++col) {
        std::array<int, 8> p{};
        for (int i = 0; i < 8; ++i) {
            p[static_cast<std::size_t>(i)] =
                plane[static_cast<std::size_t>(y - 4 + i) * stride + x + col];
        }
        if (!need_filter(p, params, edge_limit)) {
            continue;
        }
        if (high_edge_variance(p, params)) {
            common_adjust(p);
        } else if (mb_edge) {
            mb_adjust(p);
        } else {
            subblock_adjust(p);
        }
        for (int i = 0; i < 8; ++i) {
            plane[static_cast<std::size_t>(y - 4 + i) * stride + x + col] =
                static_cast<std::uint8_t>(p[static_cast<std::size_t>(i)]);
        }
    }
}

void simple_filter_vertical(std::vector<std::uint8_t>& plane, edge_span span, int edge_limit) {
    const int stride = span.stride;
    const int x = span.x;
    const int y = span.y;
    const int count = span.count;
    for (int row = 0; row < count; ++row) {
        std::uint8_t* base = &plane[static_cast<std::size_t>(y + row) * stride + x - 2];
        std::array<int, 8> p = {0, 0, base[0], base[1], base[2], base[3], 0, 0};
        if (std::abs(p[3] - p[4]) * 2 + std::abs(p[2] - p[5]) / 2 > edge_limit) {
            continue;
        }
        common_adjust(p);
        base[1] = static_cast<std::uint8_t>(p[3]);
        base[2] = static_cast<std::uint8_t>(p[4]);
    }
}

void simple_filter_horizontal(std::vector<std::uint8_t>& plane, edge_span span, int edge_limit) {
    const int stride = span.stride;
    const int x = span.x;
    const int y = span.y;
    const int count = span.count;
    for (int col = 0; col < count; ++col) {
        std::array<int, 8> p{};
        p[2] = plane[static_cast<std::size_t>(y - 2) * stride + x + col];
        p[3] = plane[static_cast<std::size_t>(y - 1) * stride + x + col];
        p[4] = plane[static_cast<std::size_t>(y) * stride + x + col];
        p[5] = plane[static_cast<std::size_t>(y + 1) * stride + x + col];
        if (std::abs(p[3] - p[4]) * 2 + std::abs(p[2] - p[5]) / 2 > edge_limit) {
            continue;
        }
        common_adjust(p);
        plane[static_cast<std::size_t>(y - 1) * stride + x + col] =
            static_cast<std::uint8_t>(p[3]);
        plane[static_cast<std::size_t>(y) * stride + x + col] =
            static_cast<std::uint8_t>(p[4]);
    }
}

// Filters one macroblock row in the order VP8 specifies (RFC 6386
// section 15.1): for each macroblock in the row, its vertical
// macroblock edge}, its vertical subblock edges, the horizontal
// macroblock edge at its top, then its horizontal subblock edges.
// Called after row mb_y is reconstructed so the next row's prediction
// reads filtered pixels.
void filter_row(frame_planes& planes, const frame_header& header,
                const std::vector<mb_info>& mbs, int mb_w, int mb_y) {
    for (int mb_x = 0; mb_x < mb_w; ++mb_x) {
        const int x0 = mb_x * 16;
        const int cx0 = mb_x * 8;
        const mb_info& mb = mbs[(static_cast<std::size_t>(mb_y * mb_w) + static_cast<std::size_t>(mb_x))];
        const int level = mb_filter_level(header, {mb.segment, mb.y_mode});
        if (level > 0) {
            const filter_params params = make_filter_params(level, header);
            const int y0 = mb_y * 16;
            const int cy0 = mb_y * 8;
            // RFC 6386 section 15.1: the internal edges are filtered when the
            // macroblock is intra 4x4, or when it carries at least one non-zero
            // coefficient. A macroblock whose coded skip flag is 0 still counts
            // as skipped for filtering if every coefficient decoded to zero.
            const bool filter_subblocks = mb.y_mode == 4 || mb.has_coeffs;
            if (header.filter_type == 1) {
                if (mb_x > 0) {
                    simple_filter_vertical(planes.y, {planes.y_stride, x0, y0, 16}, params.mbedge_limit);
                }
                if (filter_subblocks) {
                    for (int i = 1; i < 4; ++i) {
                        simple_filter_vertical(planes.y, {planes.y_stride, x0 + i * 4, y0, 16}, params.sub_bedge_limit);
                    }
                }
                if (mb_y > 0) {
                    simple_filter_horizontal(planes.y, {planes.y_stride, x0, y0, 16}, params.mbedge_limit);
                }
                if (filter_subblocks) {
                    for (int i = 1; i < 4; ++i) {
                        simple_filter_horizontal(planes.y, {planes.y_stride, x0, y0 + i * 4, 16}, params.sub_bedge_limit);
                    }
                }
            } else {
                if (mb_x > 0) {
                    filter_vertical_edge(planes.y, {planes.y_stride, x0, y0, 16}, params, true);
                    filter_vertical_edge(planes.u, {planes.uv_stride, cx0, cy0, 8}, params, true);
                    filter_vertical_edge(planes.v, {planes.uv_stride, cx0, cy0, 8}, params, true);
                }
                if (filter_subblocks) {
                    for (int i = 1; i < 4; ++i) {
                        filter_vertical_edge(planes.y, {planes.y_stride, x0 + i * 4, y0, 16}, params, false);
                    }
                    filter_vertical_edge(planes.u, {planes.uv_stride, cx0 + 4, cy0, 8}, params, false);
                    filter_vertical_edge(planes.v, {planes.uv_stride, cx0 + 4, cy0, 8}, params, false);
                }
                if (mb_y > 0) {
                    filter_horizontal_edge(planes.y, {planes.y_stride, x0, y0, 16}, params, true);
                    filter_horizontal_edge(planes.u, {planes.uv_stride, cx0, cy0, 8}, params, true);
                    filter_horizontal_edge(planes.v, {planes.uv_stride, cx0, cy0, 8}, params, true);
                }
                if (filter_subblocks) {
                    for (int i = 1; i < 4; ++i) {
                        filter_horizontal_edge(planes.y, {planes.y_stride, x0, y0 + i * 4, 16}, params, false);
                    }
                    filter_horizontal_edge(planes.u, {planes.uv_stride, cx0, cy0 + 4, 8}, params, false);
                    filter_horizontal_edge(planes.v, {planes.uv_stride, cx0, cy0 + 4, 8}, params, false);
                }
            }
        }
    }
}

int mult_hi(int v, int coeff) {
  return (v * coeff) >> 8;
}

int clip8_yuv(int v) {
  return ((v & ~16383) == 0) ? (v >> 6) : (v < 0 ? 0 : 255);
}

int yuv_to_r(int y, int v) {
  return clip8_yuv(mult_hi(y, 19077) + mult_hi(v, 26149) - 14234);
}

int yuv_to_g(int y, int u, int v) {
  return clip8_yuv(mult_hi(y, 19077) - mult_hi(u, 6419) - mult_hi(v, 13320) + 8708);
}

int yuv_to_b(int y, int u) {
  return clip8_yuv(mult_hi(y, 19077) + mult_hi(u, 33050) - 17685);
}

std::vector<std::uint8_t> yuv_to_rgba(const frame_planes& planes, std::uint32_t width,
                                      std::uint32_t height) {
    std::vector<std::uint8_t> rgba(static_cast<std::size_t>(width) * height * 4, 255);
    const int uv_w = planes.uv_stride;
    const auto chroma_at = [&](const std::vector<std::uint8_t>& plane, int cx, int cy) {
        const int max_x = static_cast<int>((width + 1) / 2) - 1;
        const int max_y = static_cast<int>((height + 1) / 2) - 1;
        cx = clamp_int(cx, 0, max_x);
        cy = clamp_int(cy, 0, max_y);
        return static_cast<int>(plane[static_cast<std::size_t>(cy) * uv_w + cx]);
    };
    for (std::uint32_t y = 0; y < height; ++y) {
        const int cy = static_cast<int>(y / 2);
        const int cy_next = (y % 2 == 0) ? cy - 1 : cy + 1;
        for (std::uint32_t x = 0; x < width; ++x) {
            const int cx = static_cast<int>(x / 2);
            const int cx_next = (x % 2 == 0) ? cx - 1 : cx + 1;
            const int luma = planes.y[static_cast<std::size_t>(y) * planes.y_stride + x];
            const auto upsample = [&](const std::vector<std::uint8_t>& plane) {
                const int c00 = chroma_at(plane, cx, cy);
                const int c10 = chroma_at(plane, cx_next, cy);
                const int c01 = chroma_at(plane, cx, cy_next);
                const int c11 = chroma_at(plane, cx_next, cy_next);
                return (9 * c00 + 3 * c10 + 3 * c01 + c11 + 8) >> 4;
            };
            const int u = upsample(planes.u);
            const int v = upsample(planes.v);
            std::uint8_t* dst = &rgba[(static_cast<std::size_t>(y) * width + x) * 4];
            dst[0] = static_cast<std::uint8_t>(yuv_to_r(luma, v));
            dst[1] = static_cast<std::uint8_t>(yuv_to_g(luma, u, v));
            dst[2] = static_cast<std::uint8_t>(yuv_to_b(luma, u));
            dst[3] = 255;
        }
    }
    return rgba;
}

template <typename Blocks>
bool any_nonzero(const Blocks& blocks) {
    for (const auto& block : blocks) {
        for (const int coeff : block) {
            if (coeff != 0) {
                return true;
            }
        }
    }
    return false;
}

mb_info parse_mb_info(bool_decoder& decoder, const frame_header& header,
                      std::vector<int>& above_b_modes, std::array<int, 4>& left_b_modes,
                      int mb_x) {
    mb_info mb;
    if (header.seg_enabled && header.seg_update_map) {
        mb.segment = decode_tree(decoder, kSegmentTree.data(), header.seg_probs.data());
    }
    if (header.mb_no_coeff_skip) {
        mb.skip = decoder.read(header.prob_skip_false) != 0;
    }
    mb.y_mode = decode_tree(decoder, kYModeTree.data(), vp8::kKfYModeProbs.data());
    if (mb.y_mode == 4) {
        for (int by = 0; by < 4; ++by) {
            for (int bx = 0; bx < 4; ++bx) {
                const int above = by == 0 ? above_b_modes[(static_cast<std::size_t>(mb_x * 4) + static_cast<std::size_t>(bx))]
                                          : mb.b_modes[(static_cast<std::size_t>((by - 1) * 4) + static_cast<std::size_t>(bx))];
                const int left = bx == 0 ? left_b_modes[static_cast<std::size_t>(by)]
                                         : mb.b_modes[static_cast<std::size_t>(by * 4 + bx - 1)];
                const std::size_t prob_index =
                    (static_cast<std::size_t>(above) * 10 + static_cast<std::size_t>(left)) * 9;
                mb.b_modes[(static_cast<std::size_t>(by) * 4 + static_cast<std::size_t>(bx))] =
                    decode_tree(decoder, kBModeTree.data(), &vp8::kKfBModeProbs[prob_index]);
            }
        }
    }
    mb.uv_mode = decode_tree(decoder, kUvModeTree.data(), vp8::kKfUvModeProbs.data());
    for (int bx = 0; bx < 4; ++bx) {
        above_b_modes[(static_cast<std::size_t>(mb_x * 4) + static_cast<std::size_t>(bx))] =
            mb.y_mode == 4 ? mb.b_modes[(12 + static_cast<std::size_t>(bx))]
                           : b_mode_context_value(mb.y_mode);
    }
    for (int by = 0; by < 4; ++by) {
        left_b_modes[static_cast<std::size_t>(by)] =
            mb.y_mode == 4 ? mb.b_modes[(static_cast<std::size_t>(by * 4) + 3)]
                           : b_mode_context_value(mb.y_mode);
    }
    return mb;
}

struct token_contexts {
    std::vector<int> above_y;
    std::vector<int> above_y2;
    std::vector<int> above_u;
    std::vector<int> above_v;
    std::array<int, 4> left_y{};
    int left_y2 = 0;
    std::array<int, 2> left_u{};
    std::array<int, 2> left_v{};
};

void reconstruct_mb(frame_planes& planes, const mb_info& mb, int mb_x, int mb_y, int mb_w,
                    const std::array<std::array<std::int16_t, 16>, 16>& y_coeffs,
                    const std::array<std::array<std::int16_t, 16>, 4>& u_coeffs,
                    const std::array<std::array<std::int16_t, 16>, 4>& v_coeffs) {
    const int stride = planes.y_stride;
    std::uint8_t* y_dst =
        &planes.y[static_cast<std::size_t>(mb_y) * 16 * static_cast<std::size_t>(stride) +
                  static_cast<std::size_t>(mb_x) * 16];
    if (mb.y_mode == 4) {
        for (int by = 0; by < 4; ++by) {
            for (int bx = 0; bx < 4; ++bx) {
                std::uint8_t* block = y_dst + static_cast<std::size_t>(by) * 4 * static_cast<std::size_t>(stride) +
                        static_cast<std::size_t>(bx) * 4;
                const b_neighbors neighbors = gather_b_neighbors(planes, {mb_x, mb_y, mb_w, bx, by});
                predict_b_block(mb.b_modes[(static_cast<std::size_t>(by) * 4 + static_cast<std::size_t>(bx))], neighbors,

                                block, stride);
                std::array<std::int16_t, 16> residual{};
                idct4x4(y_coeffs[(static_cast<std::size_t>(by) * 4 + static_cast<std::size_t>(bx))].data(), residual.data());
                add_residual(block, stride, residual.data());
            }
        }
    } else {
        predict_16x16(mb.y_mode, planes, mb_x, mb_y, y_dst);
        for (int by = 0; by < 4; ++by) {
            for (int bx = 0; bx < 4; ++bx) {
                std::array<std::int16_t, 16> residual{};
                idct4x4(y_coeffs[(static_cast<std::size_t>(by) * 4 + static_cast<std::size_t>(bx))].data(), residual.data());
                add_residual(y_dst + static_cast<std::size_t>(by) * 4 * static_cast<std::size_t>(stride) +
                        static_cast<std::size_t>(bx) * 4, stride, residual.data());
            }
        }
    }
    const int uv_stride = planes.uv_stride;
    std::uint8_t* u_dst = &planes.u[static_cast<std::size_t>(mb_y) * 8 * static_cast<std::size_t>(uv_stride) +
                  static_cast<std::size_t>(mb_x) * 8];
    std::uint8_t* v_dst = &planes.v[static_cast<std::size_t>(mb_y) * 8 * static_cast<std::size_t>(uv_stride) +
                  static_cast<std::size_t>(mb_x) * 8];
    predict_8x8(mb.uv_mode, planes.u, uv_stride, mb_x, mb_y, u_dst);
    predict_8x8(mb.uv_mode, planes.v, uv_stride, mb_x, mb_y, v_dst);
    for (int by = 0; by < 2; ++by) {
        for (int bx = 0; bx < 2; ++bx) {
            std::array<std::int16_t, 16> residual{};
            idct4x4(u_coeffs[(static_cast<std::size_t>(by * 2) + static_cast<std::size_t>(bx))].data(), residual.data());
            add_residual(u_dst + static_cast<std::size_t>(by) * 4 * static_cast<std::size_t>(uv_stride) +
                        static_cast<std::size_t>(bx) * 4, uv_stride, residual.data());
            idct4x4(v_coeffs[(static_cast<std::size_t>(by * 2) + static_cast<std::size_t>(bx))].data(), residual.data());
            add_residual(v_dst + static_cast<std::size_t>(by) * 4 * static_cast<std::size_t>(uv_stride) +
                        static_cast<std::size_t>(bx) * 4, uv_stride, residual.data());
        }
    }
}

}  // namespace

result<std::vector<std::uint8_t>> decode_vp8(std::span<const std::uint8_t> bitstream,
                                             const webp_limits& limits,
                                             std::uint32_t& width, std::uint32_t& height) {
    if (bitstream.size() < 10) {
        return result<std::vector<std::uint8_t>>::err(truncated_error());
    }
    const std::uint32_t tag = static_cast<std::uint32_t>(bitstream[0]) |
                              (static_cast<std::uint32_t>(bitstream[1]) << 8) |
                              (static_cast<std::uint32_t>(bitstream[2]) << 16);
    const int frame_type = static_cast<int>(tag & 1u);
    if (frame_type != 0) {
        return result<std::vector<std::uint8_t>>::err(invalid_error("VP8 interframes are not valid WebP frames"));
    }
    const std::size_t part0_size = static_cast<std::size_t>((tag >> 5) & 0x7ffffu);
    if (bitstream[3] != 0x9d || bitstream[4] != 0x01 || bitstream[5] != 0x2a) {
        return result<std::vector<std::uint8_t>>::err(invalid_error("VP8 keyframe start code mismatch"));
    }
    width = (static_cast<std::uint32_t>(bitstream[6]) |
             (static_cast<std::uint32_t>(bitstream[7]) << 8)) &
            0x3fffu;
    height = (static_cast<std::uint32_t>(bitstream[8]) |
              (static_cast<std::uint32_t>(bitstream[9]) << 8)) &
             0x3fffu;
    if (width == 0 || height == 0) {
        return result<std::vector<std::uint8_t>>::err(invalid_error("VP8 dimensions must be positive"));
    }
    auto gate = checked_decoded_bytes({width, height, 8, limits.max_dimension, limits.max_decoded_bytes});
    if (!gate.has_value()) {
        return result<std::vector<std::uint8_t>>::err(gate.error());
    }
    if (10 + part0_size > bitstream.size()) {
        return result<std::vector<std::uint8_t>>::err(truncated_error());
    }
    bool_decoder mode_decoder(bitstream.subspan(10, part0_size));
    auto header = parse_frame_header(mode_decoder);
    if (!header.has_value()) {
        return result<std::vector<std::uint8_t>>::err(header.error());
    }
    if (mode_decoder.exhausted()) {
        return result<std::vector<std::uint8_t>>::err(truncated_error());
    }
    const int num_parts = header.value().num_token_partitions;
    const std::size_t sizes_offset = 10 + part0_size;
    const std::size_t sizes_bytes = static_cast<std::size_t>(num_parts - 1) * 3;
    if (sizes_offset + sizes_bytes > bitstream.size()) {
        return result<std::vector<std::uint8_t>>::err(truncated_error());
    }
    std::vector<bool_decoder> token_decoders;
    token_decoders.reserve(static_cast<std::size_t>(num_parts));
    std::size_t offset = sizes_offset + sizes_bytes;
    for (int part = 0; part < num_parts; ++part) {
        std::size_t part_size = 0;
        if (part + 1 < num_parts) {
            const std::size_t size_pos = sizes_offset + static_cast<std::size_t>(part) * 3;
            part_size = static_cast<std::size_t>(bitstream[size_pos]) |
                        (static_cast<std::size_t>(bitstream[size_pos + 1]) << 8) |
                        (static_cast<std::size_t>(bitstream[size_pos + 2]) << 16);
        } else {
            part_size = bitstream.size() - offset;
        }
        if (offset + part_size > bitstream.size()) {
            return result<std::vector<std::uint8_t>>::err(truncated_error());
        }
        token_decoders.emplace_back(bitstream.subspan(offset, part_size));
        offset += part_size;
    }
    const int mb_w = static_cast<int>((width + 15) / 16);
    const int mb_h = static_cast<int>((height + 15) / 16);
    frame_planes planes;
    planes.y_stride = mb_w * 16;
    planes.uv_stride = mb_w * 8;
    planes.y.assign(static_cast<std::size_t>(planes.y_stride) * mb_h * 16, 0);
    planes.u.assign(static_cast<std::size_t>(planes.uv_stride) * mb_h * 8, 0);
    planes.v.assign(static_cast<std::size_t>(planes.uv_stride) * mb_h * 8, 0);
    std::vector<mb_info> mbs;
    mbs.reserve(static_cast<std::size_t>(mb_w) * mb_h);
    token_contexts contexts;
    contexts.above_y.assign(static_cast<std::size_t>(mb_w) * 4, 0);
    contexts.above_y2.assign(static_cast<std::size_t>(mb_w), 0);
    contexts.above_u.assign(static_cast<std::size_t>(mb_w) * 2, 0);
    contexts.above_v.assign(static_cast<std::size_t>(mb_w) * 2, 0);
    std::vector<int> above_b_modes(static_cast<std::size_t>(mb_w) * 4, 0);
    for (int mb_y = 0; mb_y < mb_h; ++mb_y) {
        contexts.left_y.fill(0);
        contexts.left_y2 = 0;
        contexts.left_u.fill(0);
        contexts.left_v.fill(0);
        std::array<int, 4> left_b_modes = {0, 0, 0, 0};
        bool_decoder& tokens = token_decoders[static_cast<std::size_t>(mb_y % num_parts)];
        for (int mb_x = 0; mb_x < mb_w; ++mb_x) {
            mb_info mb = parse_mb_info(mode_decoder, header.value(), above_b_modes, left_b_modes, mb_x);
            const quantizers quant = make_quantizers(header.value(), mb.segment);
            std::array<std::array<std::int16_t, 16>, 16> y_coeffs{};
            std::array<std::array<std::int16_t, 16>, 4> u_coeffs{};
            std::array<std::array<std::int16_t, 16>, 4> v_coeffs{};
            for (auto& block : y_coeffs) {
                block.fill(0);
            }
            for (auto& block : u_coeffs) {
                block.fill(0);
            }
            for (auto& block : v_coeffs) {
                block.fill(0);
            }
            if (!mb.skip) {
                std::array<std::int16_t, 16> dc_values{};
                dc_values.fill(0);
                if (mb.y_mode != 4) {
                    const int ctx = contexts.above_y2[static_cast<std::size_t>(mb_x)] +
                                    contexts.left_y2;
                    const block_result y2 = decode_block(tokens, header.value(), {1, ctx, quant.y2_dc, quant.y2_ac}, true);
                    walsh4x4(y2.coeffs.data(), dc_values.data());
                    contexts.above_y2[static_cast<std::size_t>(mb_x)] = y2.nonzero ? 1 : 0;
                    contexts.left_y2 = y2.nonzero ? 1 : 0;
                }
                for (int by = 0; by < 4; ++by) {
                    for (int bx = 0; bx < 4; ++bx) {
                        const int ctx =
                            contexts.above_y[(static_cast<std::size_t>(mb_x * 4) + static_cast<std::size_t>(bx))] +
                            contexts.left_y[static_cast<std::size_t>(by)];
                        const bool is_b_pred = mb.y_mode == 4;
                        block_result block = decode_block(tokens, header.value(), {is_b_pred ? 3 : 0, ctx, quant.y1_dc, quant.y1_ac}, is_b_pred);
                        if (!is_b_pred) {
                            block.coeffs[0] = dc_values[(static_cast<std::size_t>(by) * 4 + static_cast<std::size_t>(bx))];
                        }
                        y_coeffs[(static_cast<std::size_t>(by) * 4 + static_cast<std::size_t>(bx))] = block.coeffs;
                        contexts.above_y[(static_cast<std::size_t>(mb_x * 4) + static_cast<std::size_t>(bx))] =
                            block.nonzero ? 1 : 0;
                        contexts.left_y[static_cast<std::size_t>(by)] = block.nonzero ? 1 : 0;
                    }
                }
            // VP8 stores all four U blocks before the four V blocks.
            for (int by = 0; by < 2; ++by) {
                for (int bx = 0; bx < 2; ++bx) {
                    const int u_ctx =
                        contexts.above_u[(static_cast<std::size_t>(mb_x * 2) + static_cast<std::size_t>(bx))] +
                        contexts.left_u[static_cast<std::size_t>(by)];
                    const block_result ublock = decode_block(tokens, header.value(), {2, u_ctx, quant.uv_dc, quant.uv_ac}, true);
                    u_coeffs[(static_cast<std::size_t>(by * 2) + static_cast<std::size_t>(bx))] = ublock.coeffs;
                    contexts.above_u[(static_cast<std::size_t>(mb_x * 2) + static_cast<std::size_t>(bx))] =
                        ublock.nonzero ? 1 : 0;
                    contexts.left_u[static_cast<std::size_t>(by)] = ublock.nonzero ? 1 : 0;
                }
            }
            for (int by = 0; by < 2; ++by) {
                for (int bx = 0; bx < 2; ++bx) {
                    const int v_ctx =
                        contexts.above_v[(static_cast<std::size_t>(mb_x * 2) + static_cast<std::size_t>(bx))] +
                        contexts.left_v[static_cast<std::size_t>(by)];
                    const block_result vblock = decode_block(tokens, header.value(), {2, v_ctx, quant.uv_dc, quant.uv_ac}, true);
                    v_coeffs[(static_cast<std::size_t>(by * 2) + static_cast<std::size_t>(bx))] = vblock.coeffs;
                    contexts.above_v[(static_cast<std::size_t>(mb_x * 2) + static_cast<std::size_t>(bx))] =
                        vblock.nonzero ? 1 : 0;
                    contexts.left_v[static_cast<std::size_t>(by)] = vblock.nonzero ? 1 : 0;
                }
            }
            } else {
                for (int bx = 0; bx < 4; ++bx) {
                    contexts.above_y[(static_cast<std::size_t>(mb_x * 4) + static_cast<std::size_t>(bx))] = 0;
                }
                contexts.left_y.fill(0);
                contexts.above_y2[static_cast<std::size_t>(mb_x)] = 0;
                contexts.left_y2 = 0;
                for (int bx = 0; bx < 2; ++bx) {
                    contexts.above_u[(static_cast<std::size_t>(mb_x * 2) + static_cast<std::size_t>(bx))] = 0;
                    contexts.above_v[(static_cast<std::size_t>(mb_x * 2) + static_cast<std::size_t>(bx))] = 0;
                }
                contexts.left_u.fill(0);
                contexts.left_v.fill(0);
            }
            mb.has_coeffs = any_nonzero(y_coeffs) || any_nonzero(u_coeffs) || any_nonzero(v_coeffs);
            reconstruct_mb(planes, mb, mb_x, mb_y, mb_w, y_coeffs, u_coeffs, v_coeffs);
            mbs.push_back(mb);
        }
        if (mode_decoder.exhausted() || tokens.exhausted()) {
            return result<std::vector<std::uint8_t>>::err(truncated_error());
        }
        // Filter the macroblock row two rows back, not this one. The loop
        // filter rewrites the last four rows of the row above the edge it
        // filters, and those rows are still needed unfiltered as prediction
        // input for the next macroblock row. The reference decoder keeps an
        // explicit copy of the samples above each row for the same reason;
        // deferring the filter by two rows leaves those samples untouched and
        // still runs the filter over already-filtered pixels above the edge,
        // which is the order the filter expects.
        if (mb_y >= 2) {
            filter_row(planes, header.value(), mbs, mb_w, mb_y - 2);
        }
    }
    for (int row = mb_h - 2; row < mb_h; ++row) {
        if (row >= 0) {
            filter_row(planes, header.value(), mbs, mb_w, row);
        }
    }

    return result<std::vector<std::uint8_t>>::ok(yuv_to_rgba(planes, width, height));
}

}  // namespace qcore::image::detail
