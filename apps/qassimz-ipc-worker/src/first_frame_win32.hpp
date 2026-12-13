#pragma once

#include <cstdint>
#include <vector>

#include "qcore/result.hpp"

namespace qassimz::worker {
qcore::result<std::vector<std::uint8_t>> decode_first_frame_request(
    const std::vector<std::uint8_t>& payload);
}
