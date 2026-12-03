// qcore::security::crypto — portable constant-time comparison (Phase 05 PR 1).
#include "qcore/security/crypto.hpp"

#include <cstddef>
#include <cstdint>

namespace qcore::security {

bool constant_time_equal(std::span<const std::uint8_t> a,
                         std::span<const std::uint8_t> b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  // Volatile accumulator prevents optimizing compilers from turning the
  // constant-time byte scan into a short-circuiting memcmp.
  volatile std::uint8_t diff = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    diff = static_cast<std::uint8_t>(diff | static_cast<std::uint8_t>(a[i] ^ b[i]));
  }
  return diff == 0;
}

}  // namespace qcore::security
