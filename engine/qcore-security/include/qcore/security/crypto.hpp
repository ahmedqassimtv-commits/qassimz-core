// qcore::security::crypto — cryptographic primitives (Phase 05).
// Constant-time byte comparison + SHA-256 (CNG BCrypt on Windows; portable
// FIPS 180-4 implementation on non-Windows test builds).
// Pure C++20 public header: no platform or vendor headers.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "qcore/result.hpp"

namespace qcore::security {

inline constexpr std::size_t kSha256DigestBytes = 32;
using sha256_digest = std::array<std::uint8_t, kSha256DigestBytes>;

// Constant-time byte-span comparison (no early exit on content mismatch, no
// memcmp). Returns false immediately if lengths differ (lengths of tokens and
// hashes are public protocol constants).
bool constant_time_equal(std::span<const std::uint8_t> a,
                         std::span<const std::uint8_t> b) noexcept;

// Computes SHA-256 over `data` (Windows CNG BCrypt on Windows).
qcore::result<sha256_digest> sha256(std::span<const std::uint8_t> data);

}  // namespace qcore::security
