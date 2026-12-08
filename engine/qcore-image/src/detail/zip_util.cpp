// Internal minimal ZIP reader/writer implementation on pinned zlib.
#include "zip_util.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/image/format_errors.hpp"
#include "zlib_util.hpp"

namespace qcore::image::detail {

namespace {

std::uint16_t rd_le16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(p[0] |
                                    (static_cast<std::uint16_t>(p[1]) << 8U));
}

std::uint32_t rd_le32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8U) |
         (static_cast<std::uint32_t>(p[2]) << 16U) |
         (static_cast<std::uint32_t>(p[3]) << 24U);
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

}  // namespace

qcore::result<std::vector<zip_entry>> read_zip(
    std::span<const std::uint8_t> bytes) {
  if (bytes.size() < 22U) {
    return qcore::result<std::vector<zip_entry>>::err(qcore::make_error(
        errors::kBadFormat, "truncated ZIP archive", "image"));
  }
  // Locate EOCD signature 0x06054b50 near end.
  std::size_t eocd_pos = bytes.size();
  const std::size_t search_start =
      (bytes.size() > 65557U) ? (bytes.size() - 65557U) : 0U;
  for (std::size_t i = bytes.size() - 22U; i >= search_start; --i) {
    if (rd_le32(bytes.data() + i) == 0x06054B50U) {
      eocd_pos = i;
      break;
    }
    if (i == 0U) {
      break;
    }
  }
  if (eocd_pos == bytes.size()) {
    return qcore::result<std::vector<zip_entry>>::err(qcore::make_error(
        errors::kBadFormat, "ZIP EOCD record not found", "image"));
  }

  const std::uint16_t count = rd_le16(bytes.data() + eocd_pos + 10U);
  const std::uint32_t cd_off = rd_le32(bytes.data() + eocd_pos + 16U);
  std::size_t pos = cd_off;
  std::vector<zip_entry> out;
  out.reserve(count);

  for (std::uint16_t i = 0; i < count; ++i) {
    if (pos + 46U > bytes.size() || rd_le32(bytes.data() + pos) != 0x02014B50U) {
      return qcore::result<std::vector<zip_entry>>::err(qcore::make_error(
          errors::kBadFormat, "invalid ZIP central directory entry", "image"));
    }
    const std::uint16_t method = rd_le16(bytes.data() + pos + 10U);
    const std::uint32_t comp_size = rd_le32(bytes.data() + pos + 20U);
    const std::uint32_t uncomp_size = rd_le32(bytes.data() + pos + 24U);
    const std::uint16_t name_len = rd_le16(bytes.data() + pos + 28U);
    const std::uint16_t extra_len = rd_le16(bytes.data() + pos + 30U);
    const std::uint16_t comment_len = rd_le16(bytes.data() + pos + 32U);
    const std::uint32_t lfh_off = rd_le32(bytes.data() + pos + 42U);
    if (pos + 46U + name_len + extra_len + comment_len > bytes.size()) {
      return qcore::result<std::vector<zip_entry>>::err(qcore::make_error(
          errors::kBadFormat, "truncated ZIP central directory name", "image"));
    }
    std::string name(
        reinterpret_cast<const char*>(bytes.data() + pos + 46U), name_len);
    pos += 46U + name_len + extra_len + comment_len;

    if (lfh_off + 30U > bytes.size() ||
        rd_le32(bytes.data() + lfh_off) != 0x04034B50U) {
      return qcore::result<std::vector<zip_entry>>::err(qcore::make_error(
          errors::kBadFormat, "invalid ZIP local file header", "image"));
    }
    const std::uint16_t lfh_name = rd_le16(bytes.data() + lfh_off + 26U);
    const std::uint16_t lfh_extra = rd_le16(bytes.data() + lfh_off + 28U);
    const std::size_t data_off =
        static_cast<std::size_t>(lfh_off) + 30U + lfh_name + lfh_extra;
    if (data_off + comp_size > bytes.size()) {
      return qcore::result<std::vector<zip_entry>>::err(qcore::make_error(
          errors::kBadFormat, "truncated ZIP entry payload", "image"));
    }
    const auto slice = bytes.subspan(data_off, comp_size);
    std::vector<std::uint8_t> payload;
    if (method == 0U) {
      payload.assign(slice.begin(), slice.end());
    } else if (method == 8U) {
      auto inf = raw_inflate(slice, static_cast<std::size_t>(uncomp_size) + 64U);
      if (!inf.has_value()) {
        return qcore::result<std::vector<zip_entry>>::err(inf.error());
      }
      payload = std::move(inf).take_value();
    } else {
      return qcore::result<std::vector<zip_entry>>::err(qcore::make_error(
          errors::kUnsupportedFeature, "unsupported ZIP compression method",
          "image"));
    }
    out.push_back(zip_entry{std::move(name), std::move(payload), method == 8U});
  }
  return qcore::result<std::vector<zip_entry>>::ok(std::move(out));
}

qcore::result<std::vector<std::uint8_t>> write_zip(
    const std::vector<zip_entry>& entries) {
  std::vector<std::uint8_t> out;
  struct cd_rec {
    std::string name;
    std::uint16_t method = 0;
    std::uint32_t crc = 0;
    std::uint32_t comp_size = 0;
    std::uint32_t uncomp_size = 0;
    std::uint32_t lfh_off = 0;
  };
  std::vector<cd_rec> cds;
  cds.reserve(entries.size());

  for (const auto& e : entries) {
    const std::uint32_t crc = compute_crc32(e.data);
    std::vector<std::uint8_t> payload;
    std::uint16_t method = 0U;
    if (e.compress && !e.data.empty()) {
      auto def = raw_deflate(e.data);
      if (!def.has_value()) {
        return qcore::result<std::vector<std::uint8_t>>::err(def.error());
      }
      payload = std::move(def).take_value();
      method = 8U;
    } else {
      payload = e.data;
      method = 0U;
    }
    const auto lfh_off = static_cast<std::uint32_t>(out.size());
    wr_le32(out, 0x04034B50U);
    wr_le16(out, 20U);
    wr_le16(out, 0U);
    wr_le16(out, method);
    wr_le16(out, 0U);
    wr_le16(out, 0U);
    wr_le32(out, crc);
    wr_le32(out, static_cast<std::uint32_t>(payload.size()));
    wr_le32(out, static_cast<std::uint32_t>(e.data.size()));
    wr_le16(out, static_cast<std::uint16_t>(e.name.size()));
    wr_le16(out, 0U);
    out.insert(out.end(), e.name.begin(), e.name.end());
    out.insert(out.end(), payload.begin(), payload.end());
    cds.push_back(cd_rec{e.name, method, crc,
                         static_cast<std::uint32_t>(payload.size()),
                         static_cast<std::uint32_t>(e.data.size()), lfh_off});
  }

  const auto cd_off = static_cast<std::uint32_t>(out.size());
  for (const auto& c : cds) {
    wr_le32(out, 0x02014B50U);
    wr_le16(out, 20U);
    wr_le16(out, 20U);
    wr_le16(out, 0U);
    wr_le16(out, c.method);
    wr_le16(out, 0U);
    wr_le16(out, 0U);
    wr_le32(out, c.crc);
    wr_le32(out, c.comp_size);
    wr_le32(out, c.uncomp_size);
    wr_le16(out, static_cast<std::uint16_t>(c.name.size()));
    wr_le16(out, 0U);
    wr_le16(out, 0U);
    wr_le16(out, 0U);
    wr_le16(out, 0U);
    wr_le32(out, 0U);
    wr_le32(out, c.lfh_off);
    out.insert(out.end(), c.name.begin(), c.name.end());
  }
  const auto cd_size = static_cast<std::uint32_t>(out.size() - cd_off);
  wr_le32(out, 0x06054B50U);
  wr_le16(out, 0U);
  wr_le16(out, 0U);
  wr_le16(out, static_cast<std::uint16_t>(cds.size()));
  wr_le16(out, static_cast<std::uint16_t>(cds.size()));
  wr_le32(out, cd_size);
  wr_le32(out, cd_off);
  wr_le16(out, 0U);
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
}

}  // namespace qcore::image::detail
