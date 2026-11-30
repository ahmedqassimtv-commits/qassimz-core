// qcore::ipc auth implementation (Phase 4, Step 1: pure logic).
#include "qcore/ipc/auth.hpp"

#include <algorithm>

namespace qcore::ipc {

deterministic_token_source::deterministic_token_source(session_token token)
    : token_(token) {}

session_token deterministic_token_source::default_token() {
  session_token token{};
  for (std::size_t i = 0; i < token.size(); ++i) {
    token[i] = static_cast<std::uint8_t>(i);
  }
  return token;
}

qcore::result<session_token> deterministic_token_source::next_token() {
  return qcore::result<session_token>::ok(token_);
}

bool tokens_equal(const session_token& a, const session_token& b) noexcept {
  // Accumulate the xor of every byte: no early exit, no timing leak.
  std::uint8_t diff = 0;
  for (std::size_t i = 0; i < a.size(); ++i) {
    diff |= static_cast<std::uint8_t>(a[i] ^ b[i]);
  }
  return diff == 0;
}

default_authorizer::default_authorizer(
    std::vector<std::string> worker_allowlist)
    : worker_allowlist_(std::move(worker_allowlist)) {}

bool default_authorizer::is_allowed(role peer_role,
                                    std::string_view type) const noexcept {
  if (peer_role == role::host) {
    return true;
  }
  return std::find(worker_allowlist_.begin(), worker_allowlist_.end(),
                   type) != worker_allowlist_.end();
}

}  // namespace qcore::ipc
