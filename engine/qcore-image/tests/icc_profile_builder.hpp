// Test support: builds small, well-formed ICC profiles byte by byte
// so the reader and transform tests run against real profile
// structure (128-byte header, tag table, aligned tag data) without a
// binary corpus file. Malformed variants are made by patching the
// built bytes in the test that needs them.
#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace qcore::image::test_support {

inline void append_u32_be(std::vector<std::byte>& out, std::uint32_t value) {
  out.push_back(static_cast<std::byte>((value >> 24U) & 0xFFU));
  out.push_back(static_cast<std::byte>((value >> 16U) & 0xFFU));
  out.push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
  out.push_back(static_cast<std::byte>(value & 0xFFU));
}

inline void append_u16_be(std::vector<std::byte>& out, std::uint32_t value) {
  out.push_back(static_cast<std::byte>((value >> 8U) & 0xFFU));
  out.push_back(static_cast<std::byte>(value & 0xFFU));
}

inline void append_signature(std::vector<std::byte>& out,
                             std::string_view signature) {
  for (const char ch : signature) {
    out.push_back(static_cast<std::byte>(ch));
  }
}

inline void append_s15fixed16(std::vector<std::byte>& out, double value) {
  const auto raw =
      static_cast<std::int32_t>(std::lround(value * 65536.0));
  append_u32_be(out, static_cast<std::uint32_t>(raw));
}

inline void append_zeros(std::vector<std::byte>& out, std::size_t count) {
  for (std::size_t i = 0; i < count; ++i) {
    out.push_back(std::byte{0});
  }
}

inline std::vector<std::byte> xyz_tag(double x, double y, double z) {
  std::vector<std::byte> data;
  append_signature(data, "XYZ ");
  append_zeros(data, 4);
  append_s15fixed16(data, x);
  append_s15fixed16(data, y);
  append_s15fixed16(data, z);
  return data;
}

inline std::vector<std::byte> curv_gamma_tag(double gamma) {
  std::vector<std::byte> data;
  append_signature(data, "curv");
  append_zeros(data, 4);
  append_u32_be(data, 1);
  append_u16_be(data,
                static_cast<std::uint32_t>(std::lround(gamma * 256.0)));
  return data;
}

inline std::vector<std::byte> curv_identity_tag() {
  std::vector<std::byte> data;
  append_signature(data, "curv");
  append_zeros(data, 4);
  append_u32_be(data, 0);
  return data;
}

inline std::vector<std::byte> curv_table_tag(
    const std::vector<double>& values) {
  std::vector<std::byte> data;
  append_signature(data, "curv");
  append_zeros(data, 4);
  append_u32_be(data, static_cast<std::uint32_t>(values.size()));
  for (const double value : values) {
    append_u16_be(data,
                  static_cast<std::uint32_t>(std::lround(value * 65535.0)));
  }
  return data;
}

// The sRGB parametric curve (ICC 'para' type 3) with the standard
// parameter values.
inline std::vector<std::byte> para_srgb_tag() {
  std::vector<std::byte> data;
  append_signature(data, "para");
  append_zeros(data, 4);
  append_u16_be(data, 3);
  append_zeros(data, 2);
  append_s15fixed16(data, 2.4);
  append_s15fixed16(data, 0.947867298578199);
  append_s15fixed16(data, 0.052132701421854);
  append_s15fixed16(data, 0.077399380804954);
  append_s15fixed16(data, 0.04045);
  return data;
}

inline std::vector<std::byte> desc_ascii_tag(std::string_view text) {
  std::vector<std::byte> data;
  append_signature(data, "desc");
  append_zeros(data, 4);
  append_u32_be(data, static_cast<std::uint32_t>(text.size() + 1));
  for (const char ch : text) {
    data.push_back(static_cast<std::byte>(ch));
  }
  data.push_back(std::byte{0});
  return data;
}

inline std::vector<std::byte> mluc_tag(std::string_view text) {
  std::vector<std::byte> data;
  append_signature(data, "mluc");
  append_zeros(data, 4);
  append_u32_be(data, 1);
  append_u32_be(data, 12);
  append_signature(data, "en");
  append_signature(data, "US");
  append_u32_be(data, static_cast<std::uint32_t>(text.size() * 2));
  append_u32_be(data, 28);
  for (const char ch : text) {
    append_u16_be(data, static_cast<std::uint32_t>(
                            static_cast<unsigned char>(ch)));
  }
  return data;
}

inline std::vector<std::byte> text_tag(std::string_view text) {
  std::vector<std::byte> data;
  append_signature(data, "text");
  append_zeros(data, 4);
  for (const char ch : text) {
    data.push_back(static_cast<std::byte>(ch));
  }
  data.push_back(std::byte{0});
  return data;
}

struct tag_spec {
  std::string signature;
  std::vector<std::byte> data;
};

struct profile_options {
  std::uint8_t version_major_byte = 0x04;
  std::uint8_t version_minor_byte = 0x30;
  std::string device_class = "mntr";
  std::string colour_space = "RGB ";
  std::string pcs = "XYZ ";
};

// Assembles a profile: 128-byte header, tag table, then tag data
// each aligned to a 4-byte boundary, total padded to a multiple of 4
// as the ICC specification requires.
inline std::vector<std::byte> build_profile(
    const std::vector<tag_spec>& tags, const profile_options& options) {
  std::vector<std::byte> out(128, std::byte{0});
  const auto write_at = [&out](std::size_t offset,
                               std::string_view signature) {
    for (std::size_t i = 0; i < signature.size(); ++i) {
      out[offset + i] = static_cast<std::byte>(signature[i]);
    }
  };
  out[8] = static_cast<std::byte>(options.version_major_byte);
  out[9] = static_cast<std::byte>(options.version_minor_byte);
  write_at(12, options.device_class);
  write_at(16, options.colour_space);
  write_at(20, options.pcs);
  write_at(36, "acsp");
  write_at(40, "MSFT");
  // D50 illuminant at bytes 68..79.
  const std::array<double, 3> illuminant = {0.9642, 1.0, 0.8249};
  for (std::size_t i = 0; i < illuminant.size(); ++i) {
    std::vector<std::byte> encoded;
    append_s15fixed16(encoded, illuminant[i]);
    for (std::size_t j = 0; j < encoded.size(); ++j) {
      out[68 + i * 4 + j] = encoded[j];
    }
  }
  write_at(80, "QASS");
  append_u32_be(out, static_cast<std::uint32_t>(tags.size()));
  std::size_t data_offset = 128 + 4 + tags.size() * 12;
  std::vector<std::pair<std::size_t, std::size_t>> layout;
  for (const tag_spec& tag : tags) {
    if (data_offset % 4 != 0) {
      data_offset += 4 - (data_offset % 4);
    }
    layout.emplace_back(data_offset, tag.data.size());
    data_offset += tag.data.size();
  }
  std::size_t total = data_offset;
  if (total % 4 != 0) {
    total += 4 - (total % 4);
  }
  out.resize(total, std::byte{0});
  for (std::size_t i = 0; i < tags.size(); ++i) {
    const std::size_t entry = 128 + 4 + i * 12;
    for (std::size_t j = 0; j < 4; ++j) {
      out[entry + j] = static_cast<std::byte>(tags[i].signature[j]);
    }
    const auto write_u32_at = [&out](std::size_t offset,
                                     std::uint32_t value) {
      out[offset] = static_cast<std::byte>((value >> 24U) & 0xFFU);
      out[offset + 1] = static_cast<std::byte>((value >> 16U) & 0xFFU);
      out[offset + 2] = static_cast<std::byte>((value >> 8U) & 0xFFU);
      out[offset + 3] = static_cast<std::byte>(value & 0xFFU);
    };
    write_u32_at(entry + 4,
                 static_cast<std::uint32_t>(layout[i].first));
    write_u32_at(entry + 8,
                 static_cast<std::uint32_t>(layout[i].second));
    for (std::size_t j = 0; j < tags[i].data.size(); ++j) {
      out[layout[i].first + j] = tags[i].data[j];
    }
  }
  out[0] = static_cast<std::byte>((total >> 24U) & 0xFFU);
  out[1] = static_cast<std::byte>((total >> 16U) & 0xFFU);
  out[2] = static_cast<std::byte>((total >> 8U) & 0xFFU);
  out[3] = static_cast<std::byte>(total & 0xFFU);
  return out;
}

// Adobe RGB (1998) primaries in XYZ D50 (the ICC profile matrix),
// gamma 2.2 curves, D50 white.
inline std::vector<tag_spec> adobe_rgb_tags() {
  return {
      {"desc", mluc_tag("Adobe RGB (1998)")},
      {"cprt", text_tag("QASSIMZ test profile")},
      {"wtpt", xyz_tag(0.9642, 1.0, 0.8249)},
      {"rXYZ", xyz_tag(0.60974, 0.31111, 0.01947)},
      {"gXYZ", xyz_tag(0.20528, 0.62567, 0.06087)},
      {"bXYZ", xyz_tag(0.14919, 0.06322, 0.74457)},
      {"rTRC", curv_gamma_tag(2.2)},
      {"gTRC", curv_gamma_tag(2.2)},
      {"bTRC", curv_gamma_tag(2.2)},
  };
}

// sRGB primaries in XYZ D50 with identity curves, so a transform
// between this and the Adobe set isolates the matrix step.
inline std::vector<tag_spec> srgb_identity_trc_tags() {
  return {
      {"desc", mluc_tag("sRGB identity TRC")},
      {"wtpt", xyz_tag(0.9642, 1.0, 0.8249)},
      {"rXYZ", xyz_tag(0.4360657, 0.2224885, 0.0139160)},
      {"gXYZ", xyz_tag(0.3851471, 0.7168732, 0.0970764)},
      {"bXYZ", xyz_tag(0.1430664, 0.0606079, 0.7140961)},
      {"rTRC", curv_identity_tag()},
      {"gTRC", curv_identity_tag()},
      {"bTRC", curv_identity_tag()},
  };
}

inline std::vector<tag_spec> adobe_identity_trc_tags() {
  std::vector<tag_spec> tags = adobe_rgb_tags();
  for (tag_spec& tag : tags) {
    if (tag.signature == "rTRC" || tag.signature == "gTRC" ||
        tag.signature == "bTRC") {
      tag.data = curv_identity_tag();
    }
  }
  return tags;
}

}  // namespace qcore::image::test_support
