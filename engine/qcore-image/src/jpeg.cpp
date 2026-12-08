// qcore::image::jpeg — from-scratch ITU-T T.81 JPEG baseline & progressive
// decoder and baseline encoder (ORDER 56 Commit 3).
#include "qcore/image/jpeg.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/image/format_errors.hpp"

namespace qcore::image {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr std::uint32_t kMaxJpegDim = 65535U;

constexpr std::array<std::uint8_t, 64> kZigZag = {
    0,  1,  8,  16, 9,  2,  3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
    12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,  7,  14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

// Standard Annex K quantization tables (natural order).
constexpr std::array<std::uint8_t, 64> kStdLumaQuant = {
    16, 11, 10, 16, 24,  40,  51,  61,  12, 12, 14, 19, 26,  58,  60,  55,
    14, 13, 16, 24, 40,  57,  69,  56,  14, 17, 22, 29, 51,  87,  80,  62,
    18, 22, 37, 56, 68,  109, 103, 77,  24, 35, 55, 64, 81,  104, 113, 92,
    49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};

constexpr std::array<std::uint8_t, 64> kStdChromaQuant = {
    17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99,
    24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99};

// Standard Annex K Huffman tables.
constexpr std::array<std::uint8_t, 16> kDcLumaBits = {
    0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
constexpr std::array<std::uint8_t, 12> kDcLumaVals = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};

constexpr std::array<std::uint8_t, 16> kDcChromaBits = {
    0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
constexpr std::array<std::uint8_t, 12> kDcChromaVals = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};

constexpr std::array<std::uint8_t, 16> kAcLumaBits = {
    0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 125};
constexpr std::array<std::uint8_t, 162> kAcLumaVals = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06,
    0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xA1, 0x08,
    0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72,
    0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2A, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44, 0x45,
    0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59,
    0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74, 0x75,
    0x76, 0x77, 0x78, 0x79, 0x7A, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0xA2, 0xA3,
    0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6,
    0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9,
    0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xE1, 0xE2,
    0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF1, 0xF2, 0xF3, 0xF4,
    0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA};

constexpr std::array<std::uint8_t, 16> kAcChromaBits = {
    0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 119};
constexpr std::array<std::uint8_t, 162> kAcChromaVals = {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41,
    0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91,
    0xA1, 0xB1, 0xC1, 0x09, 0x23, 0x33, 0x52, 0xF0, 0x15, 0x62, 0x72, 0xD1,
    0x0A, 0x16, 0x24, 0x34, 0xE1, 0x25, 0xF1, 0x17, 0x18, 0x19, 0x1A, 0x26,
    0x27, 0x28, 0x29, 0x2A, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x43, 0x44,
    0x45, 0x46, 0x47, 0x48, 0x49, 0x4A, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58,
    0x59, 0x5A, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x73, 0x74,
    0x75, 0x76, 0x77, 0x78, 0x79, 0x7A, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8A, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A,
    0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xB2, 0xB3, 0xB4,
    0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7,
    0xC8, 0xC9, 0xCA, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA,
    0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xF2, 0xF3, 0xF4,
    0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA};

std::uint16_t read_be16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8U) |
                                    static_cast<std::uint16_t>(p[1]));
}

void write_be16(std::vector<std::uint8_t>& out, std::uint16_t v) {
  out.push_back(static_cast<std::uint8_t>((v >> 8U) & 0xFFU));
  out.push_back(static_cast<std::uint8_t>(v & 0xFFU));
}

std::uint8_t clamp_u8(int v) {
  if (v < 0) {
    return 0U;
  }
  if (v > 255) {
    return 255U;
  }
  return static_cast<std::uint8_t>(v);
}

struct huff_decode_table {
  bool valid = false;
  std::array<int, 17> max_code{};
  std::array<int, 17> min_code{};
  std::array<int, 17> val_offset{};
  std::vector<std::uint8_t> symbols;

  void build(const std::array<std::uint8_t, 16>& counts,
             std::span<const std::uint8_t> syms) {
    symbols.assign(syms.begin(), syms.end());
    int code = 0;
    int offset = 0;
    for (int len = 1; len <= 16; ++len) {
      const int cnt = counts[static_cast<std::size_t>(len - 1)];
      if (cnt == 0) {
        max_code[static_cast<std::size_t>(len)] = -1;
      } else {
        val_offset[static_cast<std::size_t>(len)] = offset;
        min_code[static_cast<std::size_t>(len)] = code;
        max_code[static_cast<std::size_t>(len)] = code + cnt - 1;
        offset += cnt;
        code += cnt;
      }
      code <<= 1;
    }
    valid = true;
  }
};

struct bit_reader {
  std::span<const std::uint8_t> data;
  std::size_t pos = 0;
  std::uint32_t bit_buf = 0;
  int bit_count = 0;
  bool error = false;

  void clear_bits() {
    bit_buf = 0;
    bit_count = 0;
  }

  bool ensure_bits(int n) {
    while (bit_count < n) {
      if (pos >= data.size()) {
        // Pad with zero bits if at end of entropy segment.
        bit_buf <<= 8U;
        bit_count += 8;
        continue;
      }
      const std::uint8_t b = data[pos++];
      if (b == 0xFFU) {
        if (pos < data.size() && data[pos] == 0x00U) {
          ++pos;  // byte stuffing
        } else {
          --pos;
          bit_buf <<= 8U;
          bit_count += 8;
          continue;
        }
      }
      bit_buf = (bit_buf << 8U) | b;
      bit_count += 8;
    }
    return true;
  }

  int read_bits(int n) {
    if (n == 0) {
      return 0;
    }
    ensure_bits(n);
    bit_count -= n;
    return static_cast<int>((bit_buf >> static_cast<unsigned>(bit_count)) &
                            ((1U << static_cast<unsigned>(n)) - 1U));
  }

  int decode_huff(const huff_decode_table& tbl) {
    if (!tbl.valid) {
      error = true;
      return 0;
    }
    int code = 0;
    for (int len = 1; len <= 16; ++len) {
      code = (code << 1) | read_bits(1);
      if (tbl.max_code[static_cast<std::size_t>(len)] >= 0 &&
          code <= tbl.max_code[static_cast<std::size_t>(len)]) {
        const std::size_t idx =
            static_cast<std::size_t>(
                tbl.val_offset[static_cast<std::size_t>(len)]) +
            static_cast<std::size_t>(
                code - tbl.min_code[static_cast<std::size_t>(len)]);
        if (idx < tbl.symbols.size()) {
          return tbl.symbols[idx];
        }
        error = true;
        return 0;
      }
    }
    error = true;
    return 0;
  }

  int receive_extend(int nbits) {
    if (nbits == 0) {
      return 0;
    }
    int v = read_bits(nbits);
    if (v < (1 << (nbits - 1))) {
      v += (-1 << nbits) + 1;
    }
    return v;
  }

  void skip_restart_marker() {
    clear_bits();
    while (pos < data.size() && data[pos] == 0xFFU) {
      if (pos + 1U < data.size() && data[pos + 1U] >= 0xD0U &&
          data[pos + 1U] <= 0xD7U) {
        pos += 2U;
        return;
      }
      if (pos + 1U < data.size() && data[pos + 1U] == 0xFFU) {
        ++pos;
      } else {
        return;
      }
    }
  }
};

struct component_info {
  std::uint8_t id = 0;
  int h_samp = 1;
  int v_samp = 1;
  int quant_id = 0;
  int dc_tbl = 0;
  int ac_tbl = 0;
  int dc_pred = 0;
  int blocks_w = 0;
  int blocks_h = 0;
  std::vector<std::array<std::int16_t, 64>> coeffs;
};

struct dct_cos_table {
  std::array<std::array<double, 8>, 8> c{};
  dct_cos_table() {
    for (int u = 0; u < 8; ++u) {
      const double alpha = (u == 0) ? (1.0 / std::sqrt(2.0)) : 1.0;
      for (int x = 0; x < 8; ++x) {
        c[static_cast<std::size_t>(u)][static_cast<std::size_t>(x)] =
            alpha * std::cos(((2.0 * static_cast<double>(x) + 1.0) *
                              static_cast<double>(u) * kPi) /
                             16.0);
      }
    }
  }
};

const dct_cos_table& get_cos_table() {
  static const dct_cos_table kTable;
  return kTable;
}

// Integer slow IDCT mirroring libjpeg's JDCT_ISLOW (jidctint.c) so
// decoded pixels match the reference decoder exactly: two separable
// passes with 13-bit fixed-point constants; pass 1 descales by 11,
// pass 2 descales by 18 into libjpeg's post-IDCT range-limit table
// (value + 128 clamped to [0, 255], with the table's 1024 wrap).
std::int64_t idct_descale(std::int64_t v, int n)
{
  return (v + (std::int64_t{1} << (n - 1))) >> n;
}

std::uint8_t idct_range_limit(std::int64_t v)
{
  const std::int64_t idx = v & 1023;
  if (idx < 128)
  {
    return static_cast<std::uint8_t>(idx + 128);
  }
  if (idx < 512)
  {
    return 255U;
  }
  if (idx < 896)
  {
    return 0U;
  }
  return static_cast<std::uint8_t>(idx - 896);
}

// One 8-point ISLOW pass: writes the eight pre-descale outputs.
void idct_pass(const std::array<std::int64_t, 8> &in, std::array<std::int64_t, 8> &out)
{
  const std::int64_t z2 = in[2];
  const std::int64_t z3 = in[6];
  const std::int64_t z1 = (z2 + z3) * 4433;
  const std::int64_t e2 = z1 + z3 * -15137;
  const std::int64_t e3 = z1 + z2 * 6270;
  const std::int64_t e0 = (in[0] + in[4]) << 13;
  const std::int64_t e1 = (in[0] - in[4]) << 13;
  const std::int64_t t10 = e0 + e3;
  const std::int64_t t13 = e0 - e3;
  const std::int64_t t11 = e1 + e2;
  const std::int64_t t12 = e1 - e2;
  std::int64_t o0 = in[7];
  std::int64_t o1 = in[5];
  std::int64_t o2 = in[3];
  std::int64_t o3 = in[1];
  std::int64_t s1 = o0 + o3;
  std::int64_t s2 = o1 + o2;
  std::int64_t s3 = o0 + o2;
  std::int64_t s4 = o1 + o3;
  const std::int64_t s5 = (s3 + s4) * 9638;
  o0 *= 2446;
  o1 *= 16819;
  o2 *= 25172;
  o3 *= 12299;
  s1 *= -7373;
  s2 *= -20995;
  s3 *= -16069;
  s4 *= -3196;
  s3 += s5;
  s4 += s5;
  o0 += s1 + s3;
  o1 += s2 + s4;
  o2 += s2 + s3;
  o3 += s1 + s4;
  out[0] = t10 + o3;
  out[7] = t10 - o3;
  out[1] = t11 + o2;
  out[6] = t11 - o2;
  out[2] = t12 + o1;
  out[5] = t12 - o1;
  out[3] = t13 + o0;
  out[4] = t13 - o0;
}

void idct_8x8(const std::array<std::int16_t, 64> &zz, const std::array<std::uint16_t, 64> &qt, std::array<std::uint8_t, 64> &out_block)
{
  std::array<std::int64_t, 64> deq{};
  for (std::size_t i = 0; i < 64U; ++i)
  {
    deq[kZigZag[i]] = static_cast<std::int64_t>(zz[i]) * static_cast<std::int64_t>(qt[kZigZag[i]]);
  }
  std::array<std::int64_t, 64> ws{};
  for (int x = 0; x < 8; ++x)
  {
    std::array<std::int64_t, 8> in{};
    for (int r = 0; r < 8; ++r)
    {
      in[static_cast<std::size_t>(r)] = deq[static_cast<std::size_t>(r) * 8U + static_cast<std::size_t>(x)];
    }
    std::array<std::int64_t, 8> col{};
    idct_pass(in, col);
    for (int r = 0; r < 8; ++r)
    {
      ws[static_cast<std::size_t>(r) * 8U + static_cast<std::size_t>(x)] = idct_descale(col[static_cast<std::size_t>(r)], 11);
    }
  }
  for (int y = 0; y < 8; ++y)
  {
    std::array<std::int64_t, 8> in{};
    for (int c = 0; c < 8; ++c)
    {
      in[static_cast<std::size_t>(c)] = ws[static_cast<std::size_t>(y) * 8U + static_cast<std::size_t>(c)];
    }
    std::array<std::int64_t, 8> row{};
    idct_pass(in, row);
    for (int c = 0; c < 8; ++c)
    {
      out_block[static_cast<std::size_t>(y) * 8U + static_cast<std::size_t>(c)] = idct_range_limit(idct_descale(row[static_cast<std::size_t>(c)], 18));
    }
  }
  static int dbg_block = 0;
  if (dbg_block < 5)
  {
    std::fprintf(stderr, "BLK %d DEQ", dbg_block);
    for (int i = 0; i < 64; ++i)
    {
      std::fprintf(stderr, " %lld", static_cast<long long>(deq[static_cast<std::size_t>(i)]));
    }
    std::fprintf(stderr, "\nOUT");
    for (int i = 0; i < 64; ++i)
    {
      std::fprintf(stderr, " %u", static_cast<unsigned>(out_block[static_cast<std::size_t>(i)]));
    }
    std::fprintf(stderr, "\n");
  }
  ++dbg_block;
}

void fdct_8x8(const std::array<double, 64>& in_block,
              const std::array<std::uint16_t, 64>& qt,
              std::array<std::int16_t, 64>& out_zz)
{
  const auto& cos_t = get_cos_table().c;
  std::array<double, 64> tmp{};
  for (int y = 0; y < 8; ++y) {
    for (int u = 0; u < 8; ++u) {
      double sum = 0.0;
      for (int x = 0; x < 8; ++x) {
        sum += in_block[static_cast<std::size_t>(y) * 8U + static_cast<std::size_t>(x)] *
               cos_t[static_cast<std::size_t>(u)][static_cast<std::size_t>(x)];
      }
      tmp[static_cast<std::size_t>(y) * 8U + static_cast<std::size_t>(u)] = sum * 0.5;
    }
  }
  for (int v = 0; v < 8; ++v) {
    for (int u = 0; u < 8; ++u) {
      double sum = 0.0;
      for (int y = 0; y < 8; ++y) {
        sum += tmp[static_cast<std::size_t>(y) * 8U + static_cast<std::size_t>(u)] *
               cos_t[static_cast<std::size_t>(v)][static_cast<std::size_t>(y)];
      }
      const std::size_t nat = static_cast<std::size_t>(v) * 8U + static_cast<std::size_t>(u);
      const double q = static_cast<double>(qt[nat]);
      const int quantized = static_cast<int>(std::lround((sum * 0.5) / q));
      // Find zigzag index for nat.
      for (std::size_t zi = 0; zi < 64U; ++zi) {
        if (kZigZag[zi] == nat) {
          out_zz[zi] = static_cast<std::int16_t>(quantized);
          break;
        }
      }
    }
  }
}

void decode_baseline_block(bit_reader& br,
                           const huff_decode_table& dc_tbl,
                           const huff_decode_table& ac_tbl,
                           int& dc_pred,
                           std::array<std::int16_t, 64>& zz) {
  zz.fill(0);
  const int s = br.decode_huff(dc_tbl);
  const int diff = br.receive_extend(s);
  dc_pred += diff;
  zz[0] = static_cast<std::int16_t>(dc_pred);

  int k = 1;
  while (k < 64) {
    const int rs = br.decode_huff(ac_tbl);
    if (rs == 0x00) {
      break;  // EOB
    }
    if (rs == 0xF0) {
      k += 16;  // ZRL
      continue;
    }
    const int run = (rs >> 4) & 0x0F;
    const int size = rs & 0x0F;
    k += run;
    if (k >= 64) {
      break;
    }
    zz[static_cast<std::size_t>(k)] =
        static_cast<std::int16_t>(br.receive_extend(size));
    ++k;
  }
}

struct prog_scan_params {
  int ss = 0;
  int se = 63;
  int ah = 0;
  int al = 0;
};

void decode_progressive_ac_first(bit_reader& br,
                                 const huff_decode_table& ac_tbl,
                                 prog_scan_params p,
                                 int& eobrun,
                                 std::array<std::int16_t, 64>& zz) {
  if (eobrun > 0) {
    --eobrun;
    return;
  }
  int k = p.ss;
  while (k <= p.se) {
    const int rs = br.decode_huff(ac_tbl);
    const int r = (rs >> 4) & 0x0F;
    const int s = rs & 0x0F;
    if (s == 0) {
      if (r == 15) {
        k += 16;
      } else {
        eobrun = (1 << r) + br.read_bits(r) - 1;
        break;
      }
    } else {
      k += r;
      if (k > p.se) {
        break;
      }
      const int val = br.receive_extend(s);
      zz[static_cast<std::size_t>(k)] =
          static_cast<std::int16_t>(val * (1 << p.al));
      ++k;
    }
  }
}

void decode_progressive_ac_refine(bit_reader& br,
                                  const huff_decode_table& ac_tbl,
                                  prog_scan_params p,
                                  int& eobrun,
                                  std::array<std::int16_t, 64>& zz) {
  const int p1 = 1 << p.al;
  const int m1 = -p1;
  int k = p.ss;
  if (eobrun == 0) {
    while (k <= p.se) {
      const int rs = br.decode_huff(ac_tbl);
      int r = (rs >> 4) & 0x0F;
      const int s = rs & 0x0F;
      int new_val = 0;
      if (s != 0) {
        new_val = (br.read_bits(1) != 0) ? p1 : m1;
      } else if (r != 15) {
        eobrun = (1 << r) + br.read_bits(r);
        break;
      }
      while (k <= p.se) {
        auto& c = zz[static_cast<std::size_t>(k)];
        if (c != 0) {
          if (br.read_bits(1) != 0 && (c & p1) == 0) {
            c = static_cast<std::int16_t>(c + ((c >= 0) ? p1 : m1));
          }
        } else {
          if (r == 0) {
            c = static_cast<std::int16_t>(new_val);
            ++k;
            break;
          }
          --r;
        }
        ++k;
      }
    }
  }
  if (eobrun > 0) {
    while (k <= p.se) {
      auto& c = zz[static_cast<std::size_t>(k)];
      if (c != 0 && br.read_bits(1) != 0 && (c & p1) == 0) {
        c = static_cast<std::int16_t>(c + ((c >= 0) ? p1 : m1));
      }
      ++k;
    }
    --eobrun;
  }
}

struct huff_encode_table {
  std::array<std::uint16_t, 256> code{};
  std::array<std::uint8_t, 256> size{};

  void build(const std::array<std::uint8_t, 16>& counts,
             std::span<const std::uint8_t> syms) {
    code.fill(0U);
    size.fill(0U);
    std::uint32_t c = 0;
    std::size_t idx = 0;
    for (std::size_t len = 1U; len <= 16U; ++len) {
      const std::size_t cnt = counts[len - 1U];
      for (std::size_t i = 0; i < cnt && idx < syms.size(); ++i, ++idx) {
        const std::uint8_t sym = syms[idx];
        code[sym] = static_cast<std::uint16_t>(c);
        size[sym] = static_cast<std::uint8_t>(len);
        ++c;
      }
      c <<= 1U;
    }
  }
};

struct bit_writer {
  std::vector<std::uint8_t>& out;
  std::uint32_t buf = 0;
  int count = 0;

  void write_bits(std::uint32_t bits, int n) {
    buf = (buf << static_cast<unsigned>(n)) |
          (bits & ((1U << static_cast<unsigned>(n)) - 1U));
    count += n;
    while (count >= 8) {
      count -= 8;
      const auto byte = static_cast<std::uint8_t>(
          (buf >> static_cast<unsigned>(count)) & 0xFFU);
      out.push_back(byte);
      if (byte == 0xFFU) {
        out.push_back(0x00U);
      }
    }
  }

  void flush() {
    if (count > 0) {
      const int pad = 8 - count;
      write_bits((1U << static_cast<unsigned>(pad)) - 1U, pad);
    }
  }
};

int bit_category(int val) {
  int abs_v = (val < 0) ? -val : val;
  int cat = 0;
  while (abs_v > 0) {
    ++cat;
    abs_v >>= 1;
  }
  return cat;
}

void encode_block(bit_writer& bw,
                  const std::array<std::int16_t, 64>& zz,
                  int& dc_pred,
                  const huff_encode_table& dc_tbl,
                  const huff_encode_table& ac_tbl) {
  const int diff = static_cast<int>(zz[0]) - dc_pred;
  dc_pred = static_cast<int>(zz[0]);
  const int dc_cat = bit_category(diff);
  bw.write_bits(dc_tbl.code[static_cast<std::size_t>(dc_cat)],
                dc_tbl.size[static_cast<std::size_t>(dc_cat)]);
  if (dc_cat > 0) {
    const int bits = (diff < 0) ? (diff + ((1 << dc_cat) - 1)) : diff;
    bw.write_bits(static_cast<std::uint32_t>(bits), dc_cat);
  }

  int zero_run = 0;
  for (std::size_t k = 1U; k < 64U; ++k) {
    const int val = zz[k];
    if (val == 0) {
      ++zero_run;
      continue;
    }
    while (zero_run >= 16) {
      bw.write_bits(ac_tbl.code[0xF0U], ac_tbl.size[0xF0U]);
      zero_run -= 16;
    }
    const int cat = bit_category(val);
    const std::size_t sym = static_cast<std::size_t>((zero_run << 4) | cat);
    bw.write_bits(ac_tbl.code[sym], ac_tbl.size[sym]);
    const int bits = (val < 0) ? (val + ((1 << cat) - 1)) : val;
    bw.write_bits(static_cast<std::uint32_t>(bits), cat);
    zero_run = 0;
  }
  if (zero_run > 0) {
    bw.write_bits(ac_tbl.code[0x00U], ac_tbl.size[0x00U]);
  }
}

std::array<std::uint16_t, 64> scale_quant(
    const std::array<std::uint8_t, 64>& base,
    int quality) {
  const int q = std::clamp(quality, 1, 100);
  const int scale = (q < 50) ? (5000 / q) : (200 - 2 * q);
  std::array<std::uint16_t, 64> out{};
  for (std::size_t i = 0; i < 64U; ++i) {
    int v = (static_cast<int>(base[i]) * scale + 50) / 100;
    v = std::clamp(v, 1, 255);
    out[i] = static_cast<std::uint16_t>(v);
  }
  return out;
}

void write_dht(std::vector<std::uint8_t>& out,
               std::uint8_t tc_th,
               const std::array<std::uint8_t, 16>& bits,
               std::span<const std::uint8_t> vals) {
  out.push_back(0xFFU);
  out.push_back(0xC4U);
  write_be16(out, static_cast<std::uint16_t>(2U + 1U + 16U + vals.size()));
  out.push_back(tc_th);
  out.insert(out.end(), bits.begin(), bits.end());
  out.insert(out.end(), vals.begin(), vals.end());
}

}  // namespace

qcore::result<image_document> decode_jpeg(std::span<const std::uint8_t> bytes) {
  if (bytes.size() < 4U || bytes[0] != 0xFFU || bytes[1] != 0xD8U) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "invalid JPEG SOI signature", "image"));
  }

  std::array<std::array<std::uint16_t, 64>, 4> quant{};
  std::array<bool, 4> quant_valid{};
  std::array<huff_decode_table, 4> dc_tables{};
  std::array<huff_decode_table, 4> ac_tables{};
  std::vector<component_info> comps;
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  bool progressive = false;
  bool saw_sof = false;
  int max_h = 1;
  int max_v = 1;
  std::uint16_t restart_interval = 0;
  std::vector<std::uint8_t> exif_data;
  std::vector<std::pair<std::uint8_t, std::vector<std::uint8_t>>> icc_chunks;
  std::vector<preserved_block> preserved;

  std::size_t pos = 2U;
  while (pos < bytes.size()) {
    while (pos < bytes.size() && bytes[pos] != 0xFFU) {
      ++pos;
    }
    while (pos < bytes.size() && bytes[pos] == 0xFFU) {
      ++pos;
    }
    if (pos >= bytes.size()) {
      break;
    }
    const std::uint8_t marker = bytes[pos++];
    if (marker == 0xD9U) {
      break;  // EOI
    }
    if (marker == 0x00U || (marker >= 0xD0U && marker <= 0xD7U) ||
        marker == 0x01U) {
      continue;
    }
    if (pos + 2U > bytes.size()) {
      return qcore::result<image_document>::err(qcore::make_error(
          errors::kBadFormat, "truncated JPEG marker length", "image"));
    }
    const std::uint16_t seg_len = read_be16(bytes.data() + pos);
    if (seg_len < 2U || pos + seg_len > bytes.size()) {
      return qcore::result<image_document>::err(qcore::make_error(
          errors::kBadFormat, "invalid JPEG marker segment length", "image"));
    }
    const auto seg = bytes.subspan(pos + 2U, seg_len - 2U);
    pos += seg_len;

    if (marker == 0xDBU) {
      // DQT
      std::size_t off = 0;
      while (off < seg.size()) {
        const std::uint8_t pq_tq = seg[off++];
        const int pq = static_cast<int>((pq_tq >> 4U) & 0x0FU);
        const int tq = static_cast<int>(pq_tq & 0x0FU);
        if (tq >= 4 || (pq != 0 && pq != 1)) {
          return qcore::result<image_document>::err(
              qcore::make_error(errors::kBadFormat, "invalid DQT header", "image"));
        }
        const std::size_t need = (pq == 0) ? 64U : 128U;
        if (off + need > seg.size()) {
          return qcore::result<image_document>::err(
              qcore::make_error(errors::kBadFormat, "truncated DQT", "image"));
        }
        for (std::size_t i = 0; i < 64U; ++i) {
          std::uint16_t v = 0;
          if (pq == 0) {
            v = seg[off++];
          } else {
            v = read_be16(seg.data() + off);
            off += 2U;
          }
          quant[static_cast<std::size_t>(tq)][kZigZag[i]] =
              (v == 0U) ? 1U : v;
        }
        quant_valid[static_cast<std::size_t>(tq)] = true;
      }
    } else if (marker == 0xC4U) {
      // DHT
      std::size_t off = 0;
      while (off + 17U <= seg.size()) {
        const std::uint8_t tc_th = seg[off++];
        const int tc = static_cast<int>((tc_th >> 4U) & 0x0FU);
        const int th = static_cast<int>(tc_th & 0x0FU);
        if (tc > 1 || th >= 4) {
          return qcore::result<image_document>::err(
              qcore::make_error(errors::kBadFormat, "invalid DHT header", "image"));
        }
        std::array<std::uint8_t, 16> counts{};
        std::size_t total = 0;
        for (std::size_t i = 0; i < 16U; ++i) {
          counts[i] = seg[off++];
          total += counts[i];
        }
        if (off + total > seg.size()) {
          return qcore::result<image_document>::err(
              qcore::make_error(errors::kBadFormat, "truncated DHT", "image"));
        }
        const auto syms = seg.subspan(off, total);
        off += total;
        if (tc == 0) {
          dc_tables[static_cast<std::size_t>(th)].build(counts, syms);
        } else {
          ac_tables[static_cast<std::size_t>(th)].build(counts, syms);
        }
      }
    } else if (marker == 0xDDU) {
      if (seg.size() >= 2U) {
        restart_interval = read_be16(seg.data());
      }
    } else if (marker == 0xC0U || marker == 0xC1U || marker == 0xC2U) {
      // SOF0 / SOF1 / SOF2
      if (seg.size() < 6U) {
        return qcore::result<image_document>::err(
            qcore::make_error(errors::kBadFormat, "truncated SOF", "image"));
      }
      progressive = (marker == 0xC2U);
      const std::uint8_t prec = seg[0];
      height = read_be16(seg.data() + 1U);
      width = read_be16(seg.data() + 3U);
      const std::uint8_t ncomp = seg[5];
      if (prec != 8U || width == 0 || height == 0 || width > kMaxJpegDim ||
          height > kMaxJpegDim || (ncomp != 1U && ncomp != 3U) ||
          seg.size() < 6U + static_cast<std::size_t>(ncomp) * 3U) {
        return qcore::result<image_document>::err(qcore::make_error(
            errors::kUnsupportedFeature, "unsupported JPEG SOF parameters",
            "image"));
      }
      comps.clear();
      max_h = 1;
      max_v = 1;
      for (std::size_t i = 0; i < ncomp; ++i) {
        component_info ci;
        ci.id = seg[6U + i * 3U];
        ci.h_samp = static_cast<int>((seg[7U + i * 3U] >> 4U) & 0x0FU);
        ci.v_samp = static_cast<int>(seg[7U + i * 3U] & 0x0FU);
        ci.quant_id = seg[8U + i * 3U];
        if (ci.h_samp < 1 || ci.h_samp > 4 || ci.v_samp < 1 || ci.v_samp > 4 ||
            ci.quant_id >= 4) {
          return qcore::result<image_document>::err(qcore::make_error(
              errors::kBadFormat, "invalid JPEG component sampling", "image"));
        }
        max_h = std::max(max_h, ci.h_samp);
        max_v = std::max(max_v, ci.v_samp);
        comps.push_back(ci);
      }
      const int mcu_w = max_h * 8;
      const int mcu_h = max_v * 8;
      const int mcus_x = (static_cast<int>(width) + mcu_w - 1) / mcu_w;
      const int mcus_y = (static_cast<int>(height) + mcu_h - 1) / mcu_h;
      for (auto& ci : comps) {
        ci.blocks_w = mcus_x * ci.h_samp;
        ci.blocks_h = mcus_y * ci.v_samp;
        ci.coeffs.assign(static_cast<std::size_t>(ci.blocks_w) *
                             static_cast<std::size_t>(ci.blocks_h),
                         std::array<std::int16_t, 64>{});
      }
      saw_sof = true;
    } else if (marker == 0xE1U) {
      // APP1 Exif
      if (seg.size() >= 6U && std::memcmp(seg.data(), "Exif\0\0", 6U) == 0) {
        exif_data.assign(seg.begin(), seg.end());
      } else {
        preserved.push_back(preserved_block{
            "APP1", "jpeg_marker",
            std::vector<std::uint8_t>(seg.begin(), seg.end())});
      }
    } else if (marker == 0xE2U) {
      // APP2 ICC_PROFILE
      if (seg.size() >= 14U &&
          std::memcmp(seg.data(), "ICC_PROFILE\0", 12U) == 0) {
        const std::uint8_t seq = seg[12];
        icc_chunks.emplace_back(
            seq, std::vector<std::uint8_t>(seg.begin() + 14, seg.end()));
      } else {
        preserved.push_back(preserved_block{
            "APP2", "jpeg_marker",
            std::vector<std::uint8_t>(seg.begin(), seg.end())});
      }
    } else if (marker == 0xDAU) {
      // SOS
      if (!saw_sof || seg.size() < 4U) {
        return qcore::result<image_document>::err(
            qcore::make_error(errors::kBadFormat, "SOS before SOF", "image"));
      }
      const std::size_t ns = seg[0];
      if (ns == 0 || seg.size() < 1U + ns * 2U + 3U) {
        return qcore::result<image_document>::err(
            qcore::make_error(errors::kBadFormat, "invalid SOS header", "image"));
      }
      std::vector<std::size_t> scan_comps;
      for (std::size_t i = 0; i < ns; ++i) {
        const std::uint8_t cid = seg[1U + i * 2U];
        const std::uint8_t td_ta = seg[2U + i * 2U];
        bool found = false;
        for (std::size_t ci = 0; ci < comps.size(); ++ci) {
          if (comps[ci].id == cid) {
            comps[ci].dc_tbl = static_cast<int>((td_ta >> 4U) & 0x0FU);
            comps[ci].ac_tbl = static_cast<int>(td_ta & 0x0FU);
            scan_comps.push_back(ci);
            found = true;
            break;
          }
        }
        if (!found) {
          return qcore::result<image_document>::err(qcore::make_error(
              errors::kBadFormat, "SOS references unknown component", "image"));
        }
      }
      const int ss = seg[1U + ns * 2U];
      const int se = seg[2U + ns * 2U];
      const int ah = static_cast<int>((seg[3U + ns * 2U] >> 4U) & 0x0FU);
      const int al = static_cast<int>(seg[3U + ns * 2U] & 0x0FU);

      bit_reader br{bytes, pos, 0U, 0, false};
      for (auto& ci : comps) {
        ci.dc_pred = 0;
      }
      int eobrun = 0;
      int mcu_counter = 0;
      const int mcu_w = max_h * 8;
      const int mcu_h = max_v * 8;
      const int mcus_x = (static_cast<int>(width) + mcu_w - 1) / mcu_w;
      const int mcus_y = (static_cast<int>(height) + mcu_h - 1) / mcu_h;

      if (!progressive) {
        for (int my = 0; my < mcus_y; ++my) {
          for (int mx = 0; mx < mcus_x; ++mx) {
            if (restart_interval > 0 && mcu_counter > 0 &&
                (mcu_counter % static_cast<int>(restart_interval)) == 0) {
              br.skip_restart_marker();
              for (auto& ci : comps) {
                ci.dc_pred = 0;
              }
            }
            for (const std::size_t ci_idx : scan_comps) {
              auto& ci = comps[ci_idx];
              for (int vy = 0; vy < ci.v_samp; ++vy) {
                for (int hx = 0; hx < ci.h_samp; ++hx) {
                  const int bx = mx * ci.h_samp + hx;
                  const int by = my * ci.v_samp + vy;
                  decode_baseline_block(
                      br, dc_tables[static_cast<std::size_t>(ci.dc_tbl)],
                      ac_tables[static_cast<std::size_t>(ci.ac_tbl)],
                      ci.dc_pred,
                      ci.coeffs[static_cast<std::size_t>(by) * static_cast<std::size_t>(ci.blocks_w) + static_cast<std::size_t>(bx)]);
                }
              }
            }
            ++mcu_counter;
          }
        }
      } else {
        // Progressive scan: DC (ss==0) or AC (ss>0).
        if (ss == 0) {
          for (int my = 0; my < mcus_y; ++my) {
            for (int mx = 0; mx < mcus_x; ++mx) {
              if (restart_interval > 0 && mcu_counter > 0 &&
                  (mcu_counter % static_cast<int>(restart_interval)) == 0) {
                br.skip_restart_marker();
                for (auto& ci : comps) {
                  ci.dc_pred = 0;
                }
              }
              for (const std::size_t ci_idx : scan_comps) {
                auto& ci = comps[ci_idx];
                for (int vy = 0; vy < ci.v_samp; ++vy) {
                  for (int hx = 0; hx < ci.h_samp; ++hx) {
                    const int bx = mx * ci.h_samp + hx;
                    const int by = my * ci.v_samp + vy;
                    auto& zz =
                        ci.coeffs[static_cast<std::size_t>(by) * static_cast<std::size_t>(ci.blocks_w) + static_cast<std::size_t>(bx)];
                    if (ah == 0) {
                      const int s = br.decode_huff(
                          dc_tables[static_cast<std::size_t>(ci.dc_tbl)]);
                      ci.dc_pred += br.receive_extend(s);
                      zz[0] = static_cast<std::int16_t>(ci.dc_pred << al);
                    } else if (br.read_bits(1) != 0) {
                      zz[0] = static_cast<std::int16_t>(zz[0] | (1 << al));
                    }
                  }
                }
              }
              ++mcu_counter;
            }
          }
        } else {
          // Progressive AC scan: always 1 component per scan.
          auto& ci = comps[scan_comps[0]];
          const int comp_w =
              (static_cast<int>(width) * ci.h_samp + max_h - 1) / max_h;
          const int comp_h =
              (static_cast<int>(height) * ci.v_samp + max_v - 1) / max_v;
          const int bw_lim = (comp_w + 7) / 8;
          const int bh_lim = (comp_h + 7) / 8;
          const prog_scan_params sp{ss, se, ah, al};
          for (int by = 0; by < bh_lim; ++by) {
            for (int bx = 0; bx < bw_lim; ++bx) {
              if (restart_interval > 0 && mcu_counter > 0 &&
                  (mcu_counter % static_cast<int>(restart_interval)) == 0) {
                br.skip_restart_marker();
                eobrun = 0;
              }
              auto& zz =
                  ci.coeffs[static_cast<std::size_t>(by) * static_cast<std::size_t>(ci.blocks_w) + static_cast<std::size_t>(bx)];
              if (ah == 0) {
                decode_progressive_ac_first(
                    br, ac_tables[static_cast<std::size_t>(ci.ac_tbl)], sp,
                    eobrun, zz);
              } else {
                decode_progressive_ac_refine(
                    br, ac_tables[static_cast<std::size_t>(ci.ac_tbl)], sp,
                    eobrun, zz);
              }
              ++mcu_counter;
            }
          }
        }
      }
      if (br.error) {
        return qcore::result<image_document>::err(qcore::make_error(
            errors::kBadFormat, "JPEG Huffman decode error", "image"));
      }
      pos = br.pos;
    }
  }

  if (!saw_sof) {
    return qcore::result<image_document>::err(qcore::make_error(
        errors::kBadFormat, "JPEG missing SOF marker", "image"));
  }

  // Reassemble ICC chunks in sequence order.
  std::vector<std::uint8_t> icc_profile;
  if (!icc_chunks.empty()) {
    std::sort(icc_chunks.begin(), icc_chunks.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    for (const auto& chunk : icc_chunks) {
      icc_profile.insert(icc_profile.end(), chunk.second.begin(),
                         chunk.second.end());
    }
  }

  // IDCT every block per component into planar buffers.
  std::vector<std::vector<std::uint8_t>> planes(comps.size());
  for (std::size_t c = 0; c < comps.size(); ++c) {
    const auto& ci = comps[c];
    if (!quant_valid[static_cast<std::size_t>(ci.quant_id)]) {
      return qcore::result<image_document>::err(qcore::make_error(
          errors::kBadFormat, "JPEG missing quantization table", "image"));
    }
    const int pw = ci.blocks_w * 8;
    const int ph = ci.blocks_h * 8;
    planes[c].assign(static_cast<std::size_t>(pw) *
                         static_cast<std::size_t>(ph),
                     128U);
    std::array<std::uint8_t, 64> blk{};
    for (int by = 0; by < ci.blocks_h; ++by) {
      for (int bx = 0; bx < ci.blocks_w; ++bx) {
        idct_8x8(ci.coeffs[static_cast<std::size_t>(by) * static_cast<std::size_t>(ci.blocks_w) + static_cast<std::size_t>(bx)],
                 quant[static_cast<std::size_t>(ci.quant_id)], blk);
        for (int py = 0; py < 8; ++py) {
          for (int px = 0; px < 8; ++px) {
            planes[c][(static_cast<std::size_t>(by) * 8U + static_cast<std::size_t>(py)) * static_cast<std::size_t>(pw) + static_cast<std::size_t>(bx) * 8U + static_cast<std::size_t>(px)] =
                blk[static_cast<std::size_t>(py) * 8U + static_cast<std::size_t>(px)];
          }
        }
      }
    }
  }

  // Upsample each component to full resolution, mirroring the
  // fancy upsampling of libjpeg (jdsample.c) so decoded pixels
  // match the reference decoder exactly. Sampling ratios that
  // are not an exact 2x in either axis fall back to
  // nearest-neighbour replication.
  const bool is_gray = (comps.size() == 1U);
  const std::uint32_t out_ch = is_gray ? 1U : 3U;
  std::vector<std::vector<std::uint8_t>> full(comps.size());
  for (std::size_t c = 0; c < comps.size(); ++c)
  {
    const auto &ci = comps[c];
    const int pw = ci.blocks_w * 8;
    const int dw = (static_cast<int>(width) * ci.h_samp + max_h - 1) / max_h;
    const int dh = (static_cast<int>(height) * ci.v_samp + max_v - 1) / max_v;
    const int eh = (max_h % ci.h_samp == 0) ? max_h / ci.h_samp : 0;
    const int ev = (max_v % ci.v_samp == 0) ? max_v / ci.v_samp : 0;
    full[c].assign(static_cast<std::size_t>(width) * static_cast<std::size_t>(height), 128U);
    const auto at = [&](int sx, int sy) -> int
    {
      return planes[c][static_cast<std::size_t>(sy) * static_cast<std::size_t>(pw) + static_cast<std::size_t>(sx)];
    };
    const auto put = [&](int ox, int oy, int value)
    {
      if (ox < static_cast<int>(width) && oy < static_cast<int>(height))
      {
        full[c][static_cast<std::size_t>(oy) * static_cast<std::size_t>(width) + static_cast<std::size_t>(ox)] = static_cast<std::uint8_t>(value);
      }
    };
    if (eh == 2 && ev == 2)
    {
      for (int r = 0; r < dh; ++r)
      {
        for (int v = 0; v < 2; ++v)
        {
          const int rn = (v == 0) ? (r > 0 ? r - 1 : r) : (r + 1 < dh ? r + 1 : r);
          const auto colsum = [&](int cc) -> int
          {
            return at(cc, r) * 3 + at(cc, rn);
          };
          const int oy = 2 * r + v;
          const int cs0 = colsum(0);
          const int cs1 = colsum(1);
          put(0, oy, (cs0 * 4 + 8) >> 4);
          put(1, oy, (cs0 * 3 + cs1 + 7) >> 4);
          for (int cc = 1; cc + 1 < dw; ++cc)
          {
            const int cur = colsum(cc);
            put(2 * cc, oy, (cur * 3 + colsum(cc - 1) + 8) >> 4);
            put(2 * cc + 1, oy, (cur * 3 + colsum(cc + 1) + 7) >> 4);
          }
          if (dw > 1)
          {
            const int last = colsum(dw - 1);
            put(2 * (dw - 1), oy, (last * 3 + colsum(dw - 2) + 8) >> 4);
            put(2 * (dw - 1) + 1, oy, (last * 4 + 7) >> 4);
          }
        }
      }
    }
    else if (eh == 2 && ev == 1)
    {
      for (int r = 0; r < dh; ++r)
      {
        put(0, r, at(0, r));
        put(1, r, (at(0, r) * 3 + at(1, r) + 2) >> 2);
        for (int cc = 1; cc + 1 < dw; ++cc)
        {
          const int invalue = at(cc, r) * 3;
          put(2 * cc, r, (invalue + at(cc - 1, r) + 1) >> 2);
          put(2 * cc + 1, r, (invalue + at(cc + 1, r) + 2) >> 2);
        }
        if (dw > 1)
        {
          put(2 * (dw - 1), r, (at(dw - 1, r) * 3 + at(dw - 2, r) + 1) >> 2);
          put(2 * dw - 1, r, at(dw - 1, r));
        }
      }
    }
    else if (eh == 1 && ev == 2)
    {
      for (int r = 0; r < dh; ++r)
      {
        for (int v = 0; v < 2; ++v)
        {
          const int rn = (v == 0) ? (r > 0 ? r - 1 : r) : (r + 1 < dh ? r + 1 : r);
          const int bias = (v == 0) ? 1 : 2;
          for (int cc = 0; cc < dw; ++cc)
          {
            put(cc, 2 * r + v, (at(cc, r) * 3 + at(cc, rn) + bias) >> 2);
          }
        }
      }
    }
    else
    {
      for (std::uint32_t y = 0; y < height; ++y)
      {
        for (std::uint32_t x = 0; x < width; ++x)
        {
          const int sx = (static_cast<int>(x) * ci.h_samp) / max_h;
          const int sy = (static_cast<int>(y) * ci.v_samp) / max_v;
          put(static_cast<int>(x), static_cast<int>(y), at(sx, sy));
        }
      }
    }
  }
  // Convert YCbCr to RGB with the fixed-point tables of libjpeg
  // (jdcolor.c): R uses (91881*cr + 32768) >> 16, B uses
  // (116130*cb + 32768) >> 16, G uses
  // (-22554*cb + 32768 - 46802*cr) >> 16, cb/cr centred on 128.
  std::vector<std::uint8_t> pixels(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * out_ch);
  for (std::uint32_t y = 0; y < height; ++y)
  {
    for (std::uint32_t x = 0; x < width; ++x)
    {
      const std::size_t idx = static_cast<std::size_t>(y) * width + x;
      const std::size_t dst = idx * out_ch;
      if (is_gray)
      {
        pixels[dst] = full[0][idx];
      }
      else
      {
        const int yy = full[0][idx];
        const int cb = static_cast<int>(full[1][idx]) - 128;
        const int cr = static_cast<int>(full[2][idx]) - 128;
        pixels[dst] = clamp_u8(yy + ((91881 * cr + 32768) >> 16));
        pixels[dst + 1U] = clamp_u8(yy + ((-22554 * cb + 32768 - 46802 * cr) >> 16));
        pixels[dst + 2U] = clamp_u8(yy + ((116130 * cb + 32768) >> 16));
      }
    }
  }

  image_document doc;
  doc.width = width;
  doc.height = height;
  doc.mode = is_gray ? color_mode::grayscale : color_mode::rgb;
  doc.depth = bit_depth::bits8;
  doc.source_format = format_id::jpeg;
  doc.modified = false;
  doc.exif_data = std::move(exif_data);
  doc.icc_profile = std::move(icc_profile);
  doc.original_bytes.assign(bytes.begin(), bytes.end());
  doc.preserved_blocks = std::move(preserved);

  layer base;
  base.id = 1;
  base.kind = layer_kind::raster;
  base.name = "Background";
  base.width = width;
  base.height = height;
  base.channel_count = out_ch;
  base.pixels = std::move(pixels);
  doc.layers.push_back(std::move(base));
  return qcore::result<image_document>::ok(std::move(doc));
}

qcore::result<std::vector<std::uint8_t>> encode_jpeg(
    const image_document& doc,
    jpeg_encode_options options) {
  auto valid = validate_document(doc);
  if (!valid.has_value()) {
    return qcore::result<std::vector<std::uint8_t>>::err(valid.error());
  }
  // Unmodified JPEG save is byte-identical (proves zero recompression).
  if (doc.source_format == format_id::jpeg && !doc.modified &&
      !doc.original_bytes.empty()) {
    return qcore::result<std::vector<std::uint8_t>>::ok(doc.original_bytes);
  }
  if (doc.depth != bit_depth::bits8 || doc.layers.empty() ||
      doc.layers[0].kind != layer_kind::raster ||
      doc.layers[0].pixels.empty()) {
    return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
        errors::kInvalidDocument,
        "JPEG encode requires an 8-bit raster layer", "image"));
  }
  const layer& src = doc.layers[0];
  const bool is_gray = (doc.mode == color_mode::grayscale);
  if (!is_gray && doc.mode != color_mode::rgb) {
    return qcore::result<std::vector<std::uint8_t>>::err(qcore::make_error(
        errors::kUnsupportedFeature,
        "JPEG encode supports RGB and Grayscale", "image"));
  }

  const auto q_luma = scale_quant(kStdLumaQuant, options.quality);
  const auto q_chroma = scale_quant(kStdChromaQuant, options.quality);
  huff_encode_table dc_y;
  huff_encode_table ac_y;
  huff_encode_table dc_c;
  huff_encode_table ac_c;
  dc_y.build(kDcLumaBits, kDcLumaVals);
  ac_y.build(kAcLumaBits, kAcLumaVals);
  dc_c.build(kDcChromaBits, kDcChromaVals);
  ac_c.build(kAcChromaBits, kAcChromaVals);

  std::vector<std::uint8_t> out;
  out.push_back(0xFFU);
  out.push_back(0xD8U);  // SOI

  // APP0 JFIF
  out.push_back(0xFFU);
  out.push_back(0xE0U);
  write_be16(out, 16U);
  const std::array<std::uint8_t, 14> jfif = {'J', 'F', 'I', 'F', 0, 1, 1,
                                             0,   0,   1,   0,   1, 0, 0};
  out.insert(out.end(), jfif.begin(), jfif.end());

  // Preserve Exif verbatim (APP1)
  if (!doc.exif_data.empty()) {
    out.push_back(0xFFU);
    out.push_back(0xE1U);
    write_be16(out, static_cast<std::uint16_t>(2U + doc.exif_data.size()));
    out.insert(out.end(), doc.exif_data.begin(), doc.exif_data.end());
  }

  // Preserve ICC verbatim (APP2, chunked at 65519 bytes max per marker)
  if (!doc.icc_profile.empty()) {
    constexpr std::size_t kMaxChunk = 65500U;
    const std::size_t total_chunks =
        (doc.icc_profile.size() + kMaxChunk - 1U) / kMaxChunk;
    for (std::size_t i = 0; i < total_chunks; ++i) {
      const std::size_t start = i * kMaxChunk;
      const std::size_t len =
          std::min<std::size_t>(kMaxChunk, doc.icc_profile.size() - start);
      out.push_back(0xFFU);
      out.push_back(0xE2U);
      write_be16(out, static_cast<std::uint16_t>(2U + 14U + len));
      const std::array<std::uint8_t, 12> sig = {
          'I', 'C', 'C', '_', 'P', 'R', 'O', 'F', 'I', 'L', 'E', 0};
      out.insert(out.end(), sig.begin(), sig.end());
      out.push_back(static_cast<std::uint8_t>(i + 1U));
      out.push_back(static_cast<std::uint8_t>(total_chunks));
      out.insert(out.end(),
                 doc.icc_profile.begin() + static_cast<std::ptrdiff_t>(start),
                 doc.icc_profile.begin() +
                     static_cast<std::ptrdiff_t>(start + len));
    }
  }

  // DQT (table 0 luma, table 1 chroma)
  const auto write_dqt = [&](std::uint8_t id,
                             const std::array<std::uint16_t, 64>& qt) {
    out.push_back(0xFFU);
    out.push_back(0xDBU);
    write_be16(out, 67U);
    out.push_back(id);
    for (std::size_t i = 0; i < 64U; ++i) {
      out.push_back(static_cast<std::uint8_t>(qt[kZigZag[i]]));
    }
  };
  write_dqt(0U, q_luma);
  if (!is_gray) {
    write_dqt(1U, q_chroma);
  }

  // DRI if requested
  if (options.restart_interval > 0U) {
    out.push_back(0xFFU);
    out.push_back(0xDDU);
    write_be16(out, 4U);
    write_be16(out, options.restart_interval);
  }

  // SOF0
  const int y_samp = (!is_gray && options.subsample_420) ? 2 : 1;
  out.push_back(0xFFU);
  out.push_back(0xC0U);
  const std::uint8_t ncomp = is_gray ? 1U : 3U;
  write_be16(out, static_cast<std::uint16_t>(8U + ncomp * 3U));
  out.push_back(8U);
  write_be16(out, static_cast<std::uint16_t>(doc.height));
  write_be16(out, static_cast<std::uint16_t>(doc.width));
  out.push_back(ncomp);
  out.push_back(1U);
  out.push_back(static_cast<std::uint8_t>((y_samp << 4) | y_samp));
  out.push_back(0U);
  if (!is_gray) {
    out.push_back(2U);
    out.push_back(0x11U);
    out.push_back(1U);
    out.push_back(3U);
    out.push_back(0x11U);
    out.push_back(1U);
  }

  // DHT
  write_dht(out, 0x00U, kDcLumaBits, kDcLumaVals);
  write_dht(out, 0x10U, kAcLumaBits, kAcLumaVals);
  if (!is_gray) {
    write_dht(out, 0x01U, kDcChromaBits, kDcChromaVals);
    write_dht(out, 0x11U, kAcChromaBits, kAcChromaVals);
  }

  // SOS
  out.push_back(0xFFU);
  out.push_back(0xDAU);
  write_be16(out, static_cast<std::uint16_t>(6U + ncomp * 2U));
  out.push_back(ncomp);
  out.push_back(1U);
  out.push_back(0x00U);
  if (!is_gray) {
    out.push_back(2U);
    out.push_back(0x11U);
    out.push_back(3U);
    out.push_back(0x11U);
  }
  out.push_back(0U);
  out.push_back(63U);
  out.push_back(0U);

  const auto get_rgb = [&](int x, int y, double& r, double& g, double& b) {
    const int cx = std::clamp(x, 0, static_cast<int>(doc.width) - 1);
    const int cy = std::clamp(y, 0, static_cast<int>(doc.height) - 1);
    const std::size_t idx =
        (static_cast<std::size_t>(cy) * doc.width +
         static_cast<std::size_t>(cx)) *
        src.channel_count;
    if (is_gray) {
      r = g = b = static_cast<double>(src.pixels[idx]);
    } else {
      r = static_cast<double>(src.pixels[idx + 0U]);
      g = static_cast<double>(src.pixels[idx + 1U]);
      b = static_cast<double>(src.pixels[idx + 2U]);
    }
  };

  bit_writer bw{out, 0U, 0};
  int dc_pred_y = 0;
  int dc_pred_cb = 0;
  int dc_pred_cr = 0;
  const int mcu_w = y_samp * 8;
  const int mcu_h = y_samp * 8;
  const int mcus_x = (static_cast<int>(doc.width) + mcu_w - 1) / mcu_w;
  const int mcus_y = (static_cast<int>(doc.height) + mcu_h - 1) / mcu_h;
  int mcu_idx = 0;
  int rst_num = 0;

  for (int my = 0; my < mcus_y; ++my) {
    for (int mx = 0; mx < mcus_x; ++mx) {
      if (options.restart_interval > 0U && mcu_idx > 0 &&
          (mcu_idx % static_cast<int>(options.restart_interval)) == 0) {
        bw.flush();
        out.push_back(0xFFU);
        out.push_back(static_cast<std::uint8_t>(0xD0U + (rst_num & 7)));
        ++rst_num;
        dc_pred_y = dc_pred_cb = dc_pred_cr = 0;
      }
      for (int vy = 0; vy < y_samp; ++vy) {
        for (int hx = 0; hx < y_samp; ++hx) {
          std::array<double, 64> blk{};
          for (int py = 0; py < 8; ++py) {
            for (int px = 0; px < 8; ++px) {
              double r = 0.0;
              double g = 0.0;
              double b = 0.0;
              get_rgb(mx * mcu_w + hx * 8 + px, my * mcu_h + vy * 8 + py, r, g,
                      b);
              const double yy = 0.299 * r + 0.587 * g + 0.114 * b;
              blk[static_cast<std::size_t>(py) * 8U + static_cast<std::size_t>(px)] = yy - 128.0;
            }
          }
          std::array<std::int16_t, 64> zz{};
          fdct_8x8(blk, q_luma, zz);
          encode_block(bw, zz, dc_pred_y, dc_y, ac_y);
        }
      }
      if (!is_gray) {
        std::array<double, 64> cb_blk{};
        std::array<double, 64> cr_blk{};
        for (int py = 0; py < 8; ++py) {
          for (int px = 0; px < 8; ++px) {
            double cb_sum = 0.0;
            double cr_sum = 0.0;
            for (int sy = 0; sy < y_samp; ++sy) {
              for (int sx = 0; sx < y_samp; ++sx) {
                double r = 0.0;
                double g = 0.0;
                double b = 0.0;
                get_rgb(mx * mcu_w + px * y_samp + sx,
                        my * mcu_h + py * y_samp + sy, r, g, b);
                cb_sum += -0.168736 * r - 0.331264 * g + 0.5 * b;
                cr_sum += 0.5 * r - 0.418688 * g - 0.081312 * b;
              }
            }
            const double denom = static_cast<double>(y_samp * y_samp);
            cb_blk[static_cast<std::size_t>(py) * 8U + static_cast<std::size_t>(px)] = cb_sum / denom;
            cr_blk[static_cast<std::size_t>(py) * 8U + static_cast<std::size_t>(px)] = cr_sum / denom;
          }
        }
        std::array<std::int16_t, 64> zz_cb{};
        std::array<std::int16_t, 64> zz_cr{};
        fdct_8x8(cb_blk, q_chroma, zz_cb);
        fdct_8x8(cr_blk, q_chroma, zz_cr);
        encode_block(bw, zz_cb, dc_pred_cb, dc_c, ac_c);
        encode_block(bw, zz_cr, dc_pred_cr, dc_c, ac_c);
      }
      ++mcu_idx;
    }
  }

  bw.flush();
  out.push_back(0xFFU);
  out.push_back(0xD9U);  // EOI
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
}

}  // namespace qcore::image
