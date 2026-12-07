// qcore::image colour profiles, the portable ICC reader, and the
// six-step transform (ORDER 55 Part 2, rules 35-36). Portable
// implementation; see colour.hpp for the model.
#include "qcore/image/colour.hpp"

#include <algorithm>
#include <cmath>
#include <new>
#include <string>
#include <utility>

#include "detail/pixel_access.hpp"
#include "qcore/image/errors.hpp"
#include "qcore/verify.hpp"

namespace qcore::image {

namespace {

error image_error(int code, std::string message) {
  return make_error(code, std::move(message), errors::kCategory);
}

std::string signature_text(const std::array<char, 4>& signature) {
  return std::string(signature.data(), signature.size());
}

// --- big-endian ICC field access -----------------------------------------
//
// ICC numbers are big-endian. Every read is bounds-checked by the
// caller against the declared profile size before it happens; the
// helpers themselves assume the offset is in range.

std::uint32_t read_u32_be(std::span<const std::byte> bytes,
                          std::size_t offset) noexcept {
  std::uint32_t value = std::to_integer<std::uint32_t>(bytes[offset]) << 24U;
  value |= std::to_integer<std::uint32_t>(bytes[offset + 1]) << 16U;
  value |= std::to_integer<std::uint32_t>(bytes[offset + 2]) << 8U;
  value |= std::to_integer<std::uint32_t>(bytes[offset + 3]);
  return value;
}

std::uint32_t read_u16_be(std::span<const std::byte> bytes,
                          std::size_t offset) noexcept {
  const std::uint32_t high =
      std::to_integer<std::uint32_t>(bytes[offset]) << 8U;
  const std::uint32_t low = std::to_integer<std::uint32_t>(bytes[offset + 1]);
  return high | low;
}

double read_s15fixed16_be(std::span<const std::byte> bytes,
                          std::size_t offset) noexcept {
  const auto raw =
      static_cast<std::int32_t>(read_u32_be(bytes, offset));
  return static_cast<double>(raw) / 65536.0;
}

std::array<char, 4> read_signature(std::span<const std::byte> bytes,
                                   std::size_t offset) noexcept {
  std::array<char, 4> signature{};
  for (std::size_t i = 0; i < signature.size(); ++i) {
    signature[i] = static_cast<char>(std::to_integer<unsigned char>(
        bytes[offset + i]));
  }
  return signature;
}

bool signature_is(const std::array<char, 4>& signature,
                  std::string_view expected) noexcept {
  return expected.size() == signature.size() &&
         std::string_view(signature.data(), signature.size()) == expected;
}

// --- transfer functions ---------------------------------------------------

double srgb_linearise(double encoded) noexcept {
  if (encoded <= 0.04045) {
    return encoded / 12.92;
  }
  return std::pow((encoded + 0.055) / 1.055, 2.4);
}

double srgb_encode(double linear) noexcept {
  if (linear <= 0.0031308) {
    return 12.92 * linear;
  }
  return 1.055 * std::pow(linear, 1.0 / 2.4) - 0.055;
}

double gamma_linearise(double encoded, double gamma) noexcept {
  if (gamma == 1.0 || encoded <= 0.0) {
    return encoded;
  }
  return std::pow(encoded, gamma);
}

double gamma_encode(double linear, double gamma) noexcept {
  if (gamma == 1.0 || linear <= 0.0) {
    return linear;
  }
  return std::pow(linear, 1.0 / gamma);
}

// ICC 'para' curves, function types 0..4. Parameters are
// [g, a, b, c, d, e, f]. from_icc validates g > 0, a > 0 for types
// 1..4, c > 0 and a*d + b >= 0 for types 3..4, so every pow() below
// has a non-negative base on its branch.
double parametric_linearise(double encoded,
                            const transfer_function& curve) noexcept {
  const double g = curve.parameters[0];
  const double a = curve.parameters[1];
  const double b = curve.parameters[2];
  const double c = curve.parameters[3];
  const double d = curve.parameters[4];
  const double e = curve.parameters[5];
  const double f = curve.parameters[6];
  switch (curve.function_type) {
    case 0:
      return gamma_linearise(encoded, g);
    case 1:
      if (encoded >= -b / a) {
        return std::pow(a * encoded + b, g);
      }
      return 0.0;
    case 2:
      if (encoded >= -b / a) {
        return std::pow(a * encoded + b, g) + c;
      }
      return c;
    case 3:
      if (encoded >= d) {
        return std::pow(a * encoded + b, g);
      }
      return c * encoded;
    case 4:
      if (encoded >= d) {
        return std::pow(a * encoded + b, g) + e;
      }
      return c * encoded + f;
    default:
      return encoded;
  }
}

double parametric_encode(double linear,
                         const transfer_function& curve) noexcept {
  const double g = curve.parameters[0];
  const double a = curve.parameters[1];
  const double b = curve.parameters[2];
  const double c = curve.parameters[3];
  const double d = curve.parameters[4];
  const double e = curve.parameters[5];
  const double f = curve.parameters[6];
  switch (curve.function_type) {
    case 0:
      return gamma_encode(linear, g);
    case 1:
      if (linear <= 0.0) {
        return -b / a;
      }
      return (std::pow(linear, 1.0 / g) - b) / a;
    case 2:
      if (linear <= c) {
        return -b / a;
      }
      return (std::pow(linear - c, 1.0 / g) - b) / a;
    case 3:
      if (linear < c * d) {
        return linear / c;
      }
      return (std::pow(linear, 1.0 / g) - b) / a;
    case 4:
      if (linear < c * d + f) {
        return (linear - f) / c;
      }
      return (std::pow(linear - e, 1.0 / g) - b) / a;
    default:
      return linear;
  }
}

double table_linearise(double encoded,
                       const std::vector<double>& table) noexcept {
  if (table.size() < 2) {
    return encoded;
  }
  const double clamped = std::clamp(encoded, 0.0, 1.0);
  const double position =
      clamped * static_cast<double>(table.size() - 1);
  const auto index = static_cast<std::size_t>(std::floor(position));
  if (index + 1 >= table.size()) {
    return table.back();
  }
  const double fraction = position - static_cast<double>(index);
  return table[index] + fraction * (table[index + 1] - table[index]);
}

double table_encode(double linear, const std::vector<double>& table) {
  if (table.size() < 2) {
    return linear;
  }
  // The table is validated non-decreasing at profile build, so the
  // inverse is a binary search plus interpolation.
  if (linear <= table.front()) {
    return 0.0;
  }
  if (linear >= table.back()) {
    return 1.0;
  }
  const auto upper =
      std::upper_bound(table.begin(), table.end(), linear);
  const std::size_t index =
      static_cast<std::size_t>(upper - table.begin());
  const double low = table[index - 1];
  const double high = table[index];
  const double fraction = high > low ? (linear - low) / (high - low) : 0.0;
  return (static_cast<double>(index - 1) + fraction) /
         static_cast<double>(table.size() - 1);
}

}  // namespace

double transfer_function::linearise(double encoded) const {
  switch (kind) {
    case transfer_kind::srgb:
      return srgb_linearise(encoded);
    case transfer_kind::gamma:
      return gamma_linearise(encoded, gamma);
    case transfer_kind::parametric:
      return parametric_linearise(encoded, *this);
    case transfer_kind::table:
      return table_linearise(encoded, table);
  }
  return encoded;
}

double transfer_function::encode(double linear) const {
  switch (kind) {
    case transfer_kind::srgb:
      return srgb_encode(linear);
    case transfer_kind::gamma:
      return gamma_encode(linear, gamma);
    case transfer_kind::parametric:
      return parametric_encode(linear, *this);
    case transfer_kind::table:
      return table_encode(linear, table);
  }
  return linear;
}

namespace {

// --- ICC tag interpretation ------------------------------------------------

result<xyz> parse_xyz_tag(std::span<const std::byte> data,
                          std::string_view signature) {
  if (data.size() < 20 || !signature_is(read_signature(data, 0), "XYZ ")) {
    return result<xyz>::err(image_error(
        errors::kImageProfileInvalidTagData,
        "ICC tag '" + std::string(signature) +
            "' is not a well-formed XYZ tag"));
  }
  return result<xyz>::ok(xyz{read_s15fixed16_be(data, 8),
                             read_s15fixed16_be(data, 12),
                             read_s15fixed16_be(data, 16)});
}

result<transfer_function> parse_trc_tag(std::span<const std::byte> data,
                                        std::string_view signature) {
  if (data.size() < 12) {
    return result<transfer_function>::err(image_error(
        errors::kImageProfileInvalidTagData,
        "ICC tag '" + std::string(signature) +
            "' is too short to hold a transfer curve"));
  }
  const std::array<char, 4> type = read_signature(data, 0);
  transfer_function curve{};
  if (signature_is(type, "curv")) {
    const std::uint32_t count = read_u32_be(data, 8);
    if (count == 0) {
      // ICC: a curv tag with zero entries is the identity curve.
      curve.kind = transfer_kind::gamma;
      curve.gamma = 1.0;
      return result<transfer_function>::ok(std::move(curve));
    }
    if (count == 1) {
      if (data.size() < 14) {
        return result<transfer_function>::err(image_error(
            errors::kImageProfileInvalidTagData,
            "ICC tag '" + std::string(signature) +
                "' gamma curve is truncated"));
      }
      const double gamma =
          static_cast<double>(read_u16_be(data, 12)) / 256.0;
      if (!(gamma > 0.0)) {
        return result<transfer_function>::err(image_error(
            errors::kImageProfileInvalidTagData,
            "ICC tag '" + std::string(signature) +
                "' declares a non-positive gamma"));
      }
      curve.kind = transfer_kind::gamma;
      curve.gamma = gamma;
      return result<transfer_function>::ok(std::move(curve));
    }
    const std::uint64_t needed = 12ULL + 2ULL * count;
    if (needed > data.size()) {
      return result<transfer_function>::err(image_error(
          errors::kImageProfileInvalidTagData,
          "ICC tag '" + std::string(signature) + "' declares " +
              std::to_string(count) + " curve entries but holds " +
              std::to_string(data.size()) + " bytes"));
    }
    curve.kind = transfer_kind::table;
    try {
      curve.table.reserve(count);
      for (std::uint32_t i = 0; i < count; ++i) {
        const double value =
            static_cast<double>(read_u16_be(data, 12 + 2ULL * i)) /
            65535.0;
        if (!curve.table.empty() && value < curve.table.back()) {
          return result<transfer_function>::err(image_error(
              errors::kImageProfileInvalidTagData,
              "ICC tag '" + std::string(signature) +
                  "' curve table is not non-decreasing, so it has no "
                  "inverse"));
        }
        curve.table.push_back(value);
      }
    } catch (const std::bad_alloc&) {
      return result<transfer_function>::err(image_error(
          errors::kImageAllocationFailed,
          "ICC curve table allocation failed"));
    }
    return result<transfer_function>::ok(std::move(curve));
  }
  if (signature_is(type, "para")) {
    const std::uint32_t function_type = read_u16_be(data, 8);
    if (function_type > 4) {
      return result<transfer_function>::err(image_error(
          errors::kImageProfileInvalidTagData,
          "ICC tag '" + std::string(signature) +
              "' declares parametric curve type " +
              std::to_string(function_type) + ", above the maximum 4"));
    }
    constexpr std::array<std::uint32_t, 5> kParameterCounts = {1, 3, 4,
                                                                5, 7};
    const std::uint32_t parameter_count = kParameterCounts[function_type];
    if (data.size() < 12 + 4ULL * parameter_count) {
      return result<transfer_function>::err(image_error(
          errors::kImageProfileInvalidTagData,
          "ICC tag '" + std::string(signature) +
              "' parametric curve is truncated"));
    }
    curve.kind = transfer_kind::parametric;
    curve.function_type = function_type;
    for (std::uint32_t i = 0; i < parameter_count; ++i) {
      curve.parameters[i] = read_s15fixed16_be(data, 12 + 4ULL * i);
    }
    const double g = curve.parameters[0];
    const double a = curve.parameters[1];
    const double b = curve.parameters[2];
    const double c = curve.parameters[3];
    const double d = curve.parameters[4];
    const bool valid =
        g > 0.0 && (function_type == 0 || a > 0.0) &&
        (function_type < 3 || (c > 0.0 && d >= 0.0 && a * d + b >= 0.0));
    if (!valid) {
      return result<transfer_function>::err(image_error(
          errors::kImageProfileInvalidTagData,
          "ICC tag '" + std::string(signature) +
              "' parametric curve parameters are out of domain"));
    }
    return result<transfer_function>::ok(std::move(curve));
  }
  return result<transfer_function>::err(image_error(
      errors::kImageProfileInvalidTagData,
      "ICC tag '" + std::string(signature) + "' has type '" +
          signature_text(type) +
          "', neither 'curv' nor 'para'"));
}

// Best-effort profile description from the 'desc' tag ('desc' ASCII
// in v2 profiles, 'mluc' UTF-16BE in v4). The description is
// diagnostic text, never colour data: a malformed desc yields an
// empty string, not a refused profile.
std::string parse_description(std::span<const std::byte> data) {
  if (data.size() < 12) {
    return {};
  }
  const std::array<char, 4> type = read_signature(data, 0);
  std::string text;
  if (signature_is(type, "desc")) {
    const std::uint32_t count = read_u32_be(data, 8);
    const std::size_t available = data.size() - 12;
    const std::size_t take =
        std::min<std::size_t>(count > 0 ? count - 1 : 0, available);
    for (std::size_t i = 0; i < take; ++i) {
      const char ch =
          static_cast<char>(std::to_integer<unsigned char>(data[12 + i]));
      if (ch == '\0') {
        break;
      }
      text.push_back(ch);
    }
    return text;
  }
  if (signature_is(type, "mluc") && data.size() >= 28) {
    const std::uint32_t record_count = read_u32_be(data, 8);
    if (record_count == 0) {
      return {};
    }
    const std::uint32_t length = read_u32_be(data, 20);
    const std::uint32_t offset = read_u32_be(data, 24);
    if (static_cast<std::uint64_t>(offset) + length > data.size()) {
      return {};
    }
    std::size_t i = offset;
    const std::size_t end = static_cast<std::size_t>(offset) + length;
    while (i + 1 < end) {
      std::uint32_t code_point = read_u16_be(data, i);
      i += 2;
      if (code_point >= 0xD800 && code_point <= 0xDBFF && i + 1 < end) {
        const std::uint32_t low = read_u16_be(data, i);
        if (low >= 0xDC00 && low <= 0xDFFF) {
          code_point = 0x10000 + ((code_point - 0xD800) << 10U) +
                       (low - 0xDC00);
          i += 2;
        } else {
          code_point = '?';
        }
      } else if (code_point >= 0xDC00 && code_point <= 0xDFFF) {
        code_point = '?';
      }
      if (code_point < 0x80) {
        text.push_back(static_cast<char>(code_point));
      } else if (code_point < 0x800) {
        text.push_back(static_cast<char>(0xC0 | (code_point >> 6U)));
        text.push_back(static_cast<char>(0x80 | (code_point & 0x3FU)));
      } else if (code_point < 0x10000) {
        text.push_back(static_cast<char>(0xE0 | (code_point >> 12U)));
        text.push_back(
            static_cast<char>(0x80 | ((code_point >> 6U) & 0x3FU)));
        text.push_back(static_cast<char>(0x80 | (code_point & 0x3FU)));
      } else {
        text.push_back(static_cast<char>(0xF0 | (code_point >> 18U)));
        text.push_back(
            static_cast<char>(0x80 | ((code_point >> 12U) & 0x3FU)));
        text.push_back(
            static_cast<char>(0x80 | ((code_point >> 6U) & 0x3FU)));
        text.push_back(static_cast<char>(0x80 | (code_point & 0x3FU)));
      }
    }
    return text;
  }
  return {};
}

double determinant(const matrix3x3& matrix) noexcept {
  const auto& m = matrix.m;
  return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
         m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
         m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0]);
}

result<matrix3x3> inverse(const matrix3x3& matrix) {
  const double det = determinant(matrix);
  if (!(std::abs(det) >= 1e-12)) {
    return result<matrix3x3>::err(image_error(
        errors::kImageProfileInvalidTagData,
        "ICC profile matrix is singular (determinant " +
            std::to_string(det) + ")"));
  }
  const auto& m = matrix.m;
  matrix3x3 out{};
  out.m[0][0] = (m[1][1] * m[2][2] - m[1][2] * m[2][1]) / det;
  out.m[0][1] = (m[0][2] * m[2][1] - m[0][1] * m[2][2]) / det;
  out.m[0][2] = (m[0][1] * m[1][2] - m[0][2] * m[1][1]) / det;
  out.m[1][0] = (m[1][2] * m[2][0] - m[1][0] * m[2][2]) / det;
  out.m[1][1] = (m[0][0] * m[2][2] - m[0][2] * m[2][0]) / det;
  out.m[1][2] = (m[0][2] * m[1][0] - m[0][0] * m[1][2]) / det;
  out.m[2][0] = (m[1][0] * m[2][1] - m[1][1] * m[2][0]) / det;
  out.m[2][1] = (m[0][1] * m[2][0] - m[0][0] * m[2][1]) / det;
  out.m[2][2] = (m[0][0] * m[1][1] - m[0][1] * m[1][0]) / det;
  return result<matrix3x3>::ok(out);
}

matrix3x3 multiply(const matrix3x3& left, const matrix3x3& right) noexcept {
  matrix3x3 out{};
  for (std::size_t row = 0; row < 3; ++row) {
    for (std::size_t column = 0; column < 3; ++column) {
      out.m[row][column] = left.m[row][0] * right.m[0][column] +
                           left.m[row][1] * right.m[1][column] +
                           left.m[row][2] * right.m[2][column];
    }
  }
  return out;
}

// Colour-relevant equality: matrix, white point, and transfer
// functions. The description is diagnostic text and does not make
// two otherwise identical profiles different colours.
bool colour_equal(const colour_profile& left,
                  const colour_profile& right) {
  return left.matrix_to_xyz() == right.matrix_to_xyz() &&
         left.white_point() == right.white_point() &&
         left.transfer(0) == right.transfer(0) &&
         left.transfer(1) == right.transfer(1) &&
         left.transfer(2) == right.transfer(2);
}

bool has_tag(const icc_profile_info& info, std::string_view signature) {
  for (const icc_tag& tag : info.tags) {
    if (signature_is(tag.signature, signature)) {
      return true;
    }
  }
  return false;
}

}  // namespace

colour_profile::colour_profile(matrix3x3 matrix, xyz white,
                               std::array<transfer_function, 3> transfers,
                               std::string description)
    : matrix_(matrix),
      white_(white),
      transfers_(std::move(transfers)),
      description_(std::move(description)) {}

colour_profile colour_profile::srgb() {
  matrix3x3 matrix{};
  // IEC 61966-2-1 primaries, Bradford-adapted from D65 to the D50
  // connection space (the ICC sRGB profile matrix). Columns are the
  // R, G, B primaries in XYZ D50; they sum to the D50 white point.
  matrix.m[0] = {0.4360657, 0.3851471, 0.1430664};
  matrix.m[1] = {0.2224885, 0.7168732, 0.0606079};
  matrix.m[2] = {0.0139160, 0.0970764, 0.7140961};
  transfer_function srgb_curve{};
  srgb_curve.kind = transfer_kind::srgb;
  return colour_profile(matrix, xyz{0.9642, 1.0, 0.8249},
                        {srgb_curve, srgb_curve, srgb_curve},
                        "sRGB IEC61966-2.1");
}

const transfer_function& colour_profile::transfer(
    std::size_t channel) const {
  QCORE_VERIFY(channel < transfers_.size());
  return transfers_[channel];
}

result<icc_profile_info> parse_icc_profile(
    std::span<const std::byte> bytes) {
  if (bytes.size() > kIccMaxProfileBytes) {
    return result<icc_profile_info>::err(image_error(
        errors::kImageProfileTooLarge,
        "ICC profile is " + std::to_string(bytes.size()) +
            " bytes, above the " + std::to_string(kIccMaxProfileBytes) +
            "-byte reader bound"));
  }
  if (bytes.size() < kIccHeaderBytes) {
    return result<icc_profile_info>::err(image_error(
        errors::kImageProfileTruncated,
        "ICC profile truncated: " + std::to_string(bytes.size()) +
            " bytes present, the header alone needs " +
            std::to_string(kIccHeaderBytes)));
  }
  if (!signature_is(read_signature(bytes, 36), "acsp")) {
    return result<icc_profile_info>::err(image_error(
        errors::kImageProfileBadSignature,
        "ICC profile signature at byte 36 is '" +
            signature_text(read_signature(bytes, 36)) +
            "', not 'acsp'"));
  }
  icc_profile_info info{};
  info.declared_size = read_u32_be(bytes, 0);
  if (info.declared_size < kIccHeaderBytes) {
    return result<icc_profile_info>::err(image_error(
        errors::kImageProfileSizeMismatch,
        "ICC declared size " + std::to_string(info.declared_size) +
            " is smaller than the 128-byte header"));
  }
  if (info.declared_size > bytes.size()) {
    return result<icc_profile_info>::err(image_error(
        errors::kImageProfileSizeMismatch,
        "ICC declared size " + std::to_string(info.declared_size) +
            " exceeds the " + std::to_string(bytes.size()) +
            " bytes present"));
  }
  // Version is BCD: byte 8 is the major version, byte 9 packs the
  // minor version and bugfix in its nibbles.
  const std::uint32_t version_byte =
      std::to_integer<std::uint32_t>(bytes[8]);
  info.version_major = (version_byte >> 4U) * 10U + (version_byte & 0xFU);
  info.version_minor =
      std::to_integer<std::uint32_t>(bytes[9]) >> 4U;
  if (info.version_major != 2 && info.version_major != 4) {
    return result<icc_profile_info>::err(image_error(
        errors::kImageProfileUnsupportedVersion,
        "ICC profile version " + std::to_string(info.version_major) +
            "." + std::to_string(info.version_minor) +
            " is not supported; versions 2 and 4 are read"));
  }
  info.device_class = read_signature(bytes, 12);
  info.colour_space = read_signature(bytes, 16);
  info.pcs = read_signature(bytes, 20);
  if (info.declared_size < kIccHeaderBytes + 4) {
    return result<icc_profile_info>::err(image_error(
        errors::kImageProfileTruncated,
        "ICC profile truncated: declared size " +
            std::to_string(info.declared_size) +
            " ends before the tag count"));
  }
  const std::uint32_t tag_count = read_u32_be(bytes, kIccHeaderBytes);
  const std::uint64_t table_end =
      static_cast<std::uint64_t>(kIccHeaderBytes) + 4ULL +
      12ULL * static_cast<std::uint64_t>(tag_count);
  if (table_end > info.declared_size) {
    return result<icc_profile_info>::err(image_error(
        errors::kImageProfileTruncated,
        "ICC tag table of " + std::to_string(tag_count) +
            " tags extends past the declared size " +
            std::to_string(info.declared_size)));
  }
  try {
    info.tags.reserve(tag_count);
    for (std::uint32_t i = 0; i < tag_count; ++i) {
      const std::size_t entry = kIccHeaderBytes + 4 + 12ULL * i;
      icc_tag tag{};
      tag.signature = read_signature(bytes, entry);
      tag.offset = read_u32_be(bytes, entry + 4);
      tag.size = read_u32_be(bytes, entry + 8);
      const std::uint64_t tag_end =
          static_cast<std::uint64_t>(tag.offset) + tag.size;
      if (tag.offset < kIccHeaderBytes || tag_end > info.declared_size) {
        return result<icc_profile_info>::err(image_error(
            errors::kImageProfileTagOutOfBounds,
            "ICC tag '" + signature_text(tag.signature) + "' at offset " +
                std::to_string(tag.offset) + " with size " +
                std::to_string(tag.size) +
                " lies outside the declared profile size " +
                std::to_string(info.declared_size)));
      }
      info.tags.push_back(tag);
    }
  } catch (const std::bad_alloc&) {
    return result<icc_profile_info>::err(image_error(
        errors::kImageAllocationFailed,
        "ICC tag table allocation failed"));
  }
  return result<icc_profile_info>::ok(std::move(info));
}

result<std::span<const std::byte>> icc_tag_data(
    std::span<const std::byte> profile, const icc_profile_info& info,
    std::string_view signature) {
  for (const icc_tag& tag : info.tags) {
    if (!signature_is(tag.signature, signature)) {
      continue;
    }
    const std::uint64_t tag_end =
        static_cast<std::uint64_t>(tag.offset) + tag.size;
    if (tag_end > profile.size()) {
      return result<std::span<const std::byte>>::err(image_error(
          errors::kImageProfileTagOutOfBounds,
          "ICC tag '" + std::string(signature) +
              "' lies outside the profile bytes supplied"));
    }
    return result<std::span<const std::byte>>::ok(
        profile.subspan(tag.offset, tag.size));
  }
  return result<std::span<const std::byte>>::err(image_error(
      errors::kImageProfileMissingTag,
      "ICC profile has no '" + std::string(signature) + "' tag"));
}

result<colour_profile> colour_profile::from_icc(
    std::span<const std::byte> bytes) {
  auto parsed = parse_icc_profile(bytes);
  if (!parsed.has_value()) {
    return result<colour_profile>::err(parsed.error());
  }
  const icc_profile_info& info = parsed.value();
  if (!signature_is(info.colour_space, "RGB ")) {
    return result<colour_profile>::err(image_error(
        errors::kImageProfileUnsupported,
        "ICC colour space '" + signature_text(info.colour_space) +
            "' is not RGB; version 1 reads RGB matrix profiles only"));
  }
  if (!signature_is(info.pcs, "XYZ ")) {
    return result<colour_profile>::err(image_error(
        errors::kImageProfileUnsupported,
        "ICC profile connection space '" + signature_text(info.pcs) +
            "' is not XYZ; version 1 reads XYZ matrix profiles only"));
  }
  const bool has_matrix_tags = has_tag(info, "rXYZ") &&
                               has_tag(info, "gXYZ") &&
                               has_tag(info, "bXYZ");
  if (!has_matrix_tags) {
    if (has_tag(info, "A2B0") || has_tag(info, "mAB ") ||
        has_tag(info, "mBA ")) {
      return result<colour_profile>::err(image_error(
          errors::kImageProfileUnsupported,
          "ICC profile is LUT-based (no rXYZ/gXYZ/bXYZ matrix tags); "
          "the portable backend refuses it rather than converting "
          "wrongly"));
    }
    return result<colour_profile>::err(image_error(
        errors::kImageProfileMissingTag,
        "ICC profile has no complete rXYZ/gXYZ/bXYZ matrix tag set"));
  }
  auto red_data = icc_tag_data(bytes, info, "rXYZ");
  if (!red_data.has_value()) {
    return result<colour_profile>::err(red_data.error());
  }
  auto red = parse_xyz_tag(red_data.value(), "rXYZ");
  if (!red.has_value()) {
    return result<colour_profile>::err(red.error());
  }
  auto green_data = icc_tag_data(bytes, info, "gXYZ");
  if (!green_data.has_value()) {
    return result<colour_profile>::err(green_data.error());
  }
  auto green = parse_xyz_tag(green_data.value(), "gXYZ");
  if (!green.has_value()) {
    return result<colour_profile>::err(green.error());
  }
  auto blue_data = icc_tag_data(bytes, info, "bXYZ");
  if (!blue_data.has_value()) {
    return result<colour_profile>::err(blue_data.error());
  }
  auto blue = parse_xyz_tag(blue_data.value(), "bXYZ");
  if (!blue.has_value()) {
    return result<colour_profile>::err(blue.error());
  }
  auto white_data = icc_tag_data(bytes, info, "wtpt");
  if (!white_data.has_value()) {
    return result<colour_profile>::err(white_data.error());
  }
  auto white = parse_xyz_tag(white_data.value(), "wtpt");
  if (!white.has_value()) {
    return result<colour_profile>::err(white.error());
  }
  if (!(white.value().y > 0.0)) {
    return result<colour_profile>::err(image_error(
        errors::kImageProfileInvalidTagData,
        "ICC white point has non-positive Y"));
  }
  matrix3x3 matrix{};
  matrix.m[0] = {red.value().x, green.value().x, blue.value().x};
  matrix.m[1] = {red.value().y, green.value().y, blue.value().y};
  matrix.m[2] = {red.value().z, green.value().z, blue.value().z};
  auto matrix_inverse = inverse(matrix);
  if (!matrix_inverse.has_value()) {
    return result<colour_profile>::err(matrix_inverse.error());
  }
  constexpr std::array<std::string_view, 3> kTrcSignatures = {"rTRC",
                                                              "gTRC",
                                                              "bTRC"};
  std::array<transfer_function, 3> transfers{};
  for (std::size_t channel = 0; channel < kTrcSignatures.size();
       ++channel) {
    auto tag_data = icc_tag_data(bytes, info, kTrcSignatures[channel]);
    if (!tag_data.has_value()) {
      return result<colour_profile>::err(tag_data.error());
    }
    auto curve = parse_trc_tag(tag_data.value(), kTrcSignatures[channel]);
    if (!curve.has_value()) {
      return result<colour_profile>::err(curve.error());
    }
    transfers[channel] = std::move(curve).take_value();
  }
  std::string description;
  auto description_data = icc_tag_data(bytes, info, "desc");
  if (description_data.has_value()) {
    description = parse_description(description_data.value());
  }
  return result<colour_profile>::ok(colour_profile(
      matrix, white.value(), std::move(transfers), std::move(description)));
}

profiled_image::profiled_image(pixel_buffer pixels,
                               colour_profile profile,
                               bool profile_assumed_srgb)
    : pixels_(std::move(pixels)),
      profile_(std::move(profile)),
      profile_assumed_srgb_(profile_assumed_srgb) {}

result<profiled_image> profiled_image::create(
    pixel_buffer pixels, std::span<const std::byte> icc_bytes) {
  auto profile = colour_profile::from_icc(icc_bytes);
  if (!profile.has_value()) {
    return result<profiled_image>::err(profile.error());
  }
  return result<profiled_image>::ok(profiled_image(
      std::move(pixels), std::move(profile).take_value(), false));
}

profiled_image profiled_image::untagged(pixel_buffer pixels) {
  return profiled_image(std::move(pixels), colour_profile::srgb(), true);
}

colour_transform::colour_transform(colour_profile source,
                                   colour_profile destination,
                                   matrix3x3 composed, bool identity,
                                   bool matrix_identity)
    : source_(std::move(source)),
      destination_(std::move(destination)),
      composed_(composed),
      identity_(identity),
      matrix_identity_(matrix_identity) {}

result<colour_transform> colour_transform::create(
    const colour_profile& source, const colour_profile& destination) {
  const bool identity = colour_equal(source, destination);
  const bool matrix_identity =
      source.matrix_to_xyz() == destination.matrix_to_xyz();
  matrix3x3 composed{};
  composed.m[0] = {1.0, 0.0, 0.0};
  composed.m[1] = {0.0, 1.0, 0.0};
  composed.m[2] = {0.0, 0.0, 1.0};
  if (!matrix_identity) {
    auto destination_inverse = inverse(destination.matrix_to_xyz());
    if (!destination_inverse.has_value()) {
      return result<colour_transform>::err(destination_inverse.error());
    }
    composed = multiply(destination_inverse.value(),
                        source.matrix_to_xyz());
  }
  return result<colour_transform>::ok(colour_transform(
      source, destination, composed, identity, matrix_identity));
}

rgba_f colour_transform::apply_pixel(rgba_f pixel) const {
  if (identity_) {
    return pixel;
  }
  const double linear_r = source_.transfer(0).linearise(pixel.r);
  const double linear_g = source_.transfer(1).linearise(pixel.g);
  const double linear_b = source_.transfer(2).linearise(pixel.b);
  double out_r = linear_r;
  double out_g = linear_g;
  double out_b = linear_b;
  if (!matrix_identity_) {
    out_r = composed_.m[0][0] * linear_r + composed_.m[0][1] * linear_g +
            composed_.m[0][2] * linear_b;
    out_g = composed_.m[1][0] * linear_r + composed_.m[1][1] * linear_g +
            composed_.m[1][2] * linear_b;
    out_b = composed_.m[2][0] * linear_r + composed_.m[2][1] * linear_g +
            composed_.m[2][2] * linear_b;
  }
  rgba_f result{};
  result.r = destination_.transfer(0).encode(out_r);
  result.g = destination_.transfer(1).encode(out_g);
  result.b = destination_.transfer(2).encode(out_b);
  result.a = pixel.a;
  return result;
}

result<pixel_buffer> colour_transform::apply(
    const pixel_buffer& source, pixel_format destination) const {
  if (identity_) {
    // All six steps collapse (rule 35): the transform is a pure
    // format conversion, bit-exact when the format is unchanged.
    return convert(source, destination);
  }
  auto created = pixel_buffer::create(destination, source.dimensions());
  if (!created.has_value()) {
    return created;
  }
  pixel_buffer output = std::move(created).take_value();
  const std::span<std::byte> output_bytes = output.mutable_bytes();
  const std::uint32_t width = source.width();
  const std::uint32_t height = source.height();
  const bool destination_float =
      channel_kind_of(destination) == channel_kind::float32;
  for (std::uint32_t y = 0; y < height; ++y) {
    for (std::uint32_t x = 0; x < width; ++x) {
      const std::size_t index =
          static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
          static_cast<std::size_t>(x);
      const detail::straight_pixel straight =
          detail::read_straight_pixel(source, index);
      const rgba_f transformed =
          apply_pixel(rgba_f{straight.r, straight.g, straight.b,
                             straight.a});
      if (destination_float) {
        const std::size_t offset = index * 16U;
        const double alpha = detail::clamp01(transformed.a);
        detail::write_f32_le(
            output_bytes,
            detail::f32_write{
                offset,
                static_cast<float>(detail::clamp01(transformed.r) *
                                   alpha)});
        detail::write_f32_le(
            output_bytes,
            detail::f32_write{
                offset + 4,
                static_cast<float>(detail::clamp01(transformed.g) *
                                   alpha)});
        detail::write_f32_le(
            output_bytes,
            detail::f32_write{
                offset + 8,
                static_cast<float>(detail::clamp01(transformed.b) *
                                   alpha)});
        detail::write_f32_le(
            output_bytes,
            detail::f32_write{offset + 12, static_cast<float>(alpha)});
        continue;
      }
      const channel_kind to = channel_kind_of(destination);
      detail::unorm_pixel quantized{};
      quantized.r = detail::quantize_unorm(transformed.r, to);
      quantized.g = detail::quantize_unorm(transformed.g, to);
      quantized.b = detail::quantize_unorm(transformed.b, to);
      quantized.a = detail::quantize_unorm(transformed.a, to);
      if (!has_alpha(destination)) {
        const double gray = 0.2126 * detail::clamp01(transformed.r) +
                            0.7152 * detail::clamp01(transformed.g) +
                            0.0722 * detail::clamp01(transformed.b);
        const std::uint32_t gray_value = detail::quantize_unorm(gray, to);
        quantized = detail::unorm_pixel{gray_value, gray_value,
                                        gray_value, detail::max_for(to)};
      } else if (is_premultiplied(destination)) {
        const std::uint32_t max_value = detail::max_for(to);
        quantized.r = detail::premultiply_unorm(quantized.r, quantized.a,
                                                max_value);
        quantized.g = detail::premultiply_unorm(quantized.g, quantized.a,
                                                max_value);
        quantized.b = detail::premultiply_unorm(quantized.b, quantized.a,
                                                max_value);
      }
      detail::write_unorm_pixel(output_bytes, destination, index,
                                quantized);
    }
  }
  return result<pixel_buffer>::ok(std::move(output));
}

result<pixel_buffer> transform_image(
    const profiled_image& source, const colour_profile& destination_profile,
    pixel_format destination) {
  const profiled_pixels access = source.access();
  auto transform =
      colour_transform::create(access.profile, destination_profile);
  if (!transform.has_value()) {
    return result<pixel_buffer>::err(transform.error());
  }
  return transform.value().apply(access.pixels, destination);
}

}  // namespace qcore::image
