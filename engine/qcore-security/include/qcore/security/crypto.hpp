// qcore::security::crypto — cryptographic primitives (Phase 05).
// PR 1 provides constant_time_equal; PR 2 adds SHA-256 (CNG BCrypt).
// Pure C++20 public header: no platform or vendor headers.
#pragma once

#include <cstdint>
#include <span>

namespace qcore::security {

// Constant-time byte-span comparison (no early exit on content mismatch, no
// memcmp). Returns false immediately if lengths differ (lengths of tokens and
// hashes are public protocol constants).
bool constant_time_equal(std::span<const std::uint8_t> a,
                         std::span<const std::uint8_t> b) noexcept;

}  // namespace qcore::security
