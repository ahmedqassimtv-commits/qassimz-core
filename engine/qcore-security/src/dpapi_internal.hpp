// Internal DPAPI entropy table helper (shared between dpapi_envelope.cpp and
// dpapi_win32.cpp; never exposed in public headers).
#pragma once

#include <cstdint>
#include <span>

namespace qcore::security::detail {

// Returns the application entropy bytes for `entropy_id`, or an empty span if
// `entropy_id` is unknown.
std::span<const std::uint8_t> dpapi_entropy_for_id(
    std::uint8_t entropy_id) noexcept;

}  // namespace qcore::security::detail
