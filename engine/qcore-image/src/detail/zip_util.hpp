// Internal minimal ZIP reader/writer on pinned zlib (STORED & DEFLATE)
// shared by OpenRaster (.ora) and Krita (.kra).
#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <vector>

#include "qcore/result.hpp"

namespace qcore::image::detail {

struct zip_entry {
  std::string name;
  std::vector<std::uint8_t> data;
  bool compress = true;
};

[[nodiscard]] qcore::result<std::vector<zip_entry>> read_zip(
    std::span<const std::uint8_t> bytes);

[[nodiscard]] qcore::result<std::vector<std::uint8_t>> write_zip(
    const std::vector<zip_entry>& entries);

}  // namespace qcore::image::detail
