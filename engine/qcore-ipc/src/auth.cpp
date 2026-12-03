// qcore::ipc auth implementation (Phase 4, Step 1: pure logic).
#include "qcore/ipc/auth.hpp"

#include <algorithm>

#include "qcore/security/crypto.hpp"

namespace qcore::ipc {

#ifdef QASSIMZ_TESTING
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
#endif  // QASSIMZ_TESTING

bool tokens_equal(const session_token& a, const session_token& b) noexcept {
  return qcore::security::constant_time_equal(a, b);
}

default_authorizer::default_authorizer(
    std::vector<std::string> worker_allowlist,
    std::vector<std::string> worker_event_allowlist)
    : worker_allowlist_(std::move(worker_allowlist)),
      worker_event_allowlist_(std::move(worker_event_allowlist)) {}

bool default_authorizer::is_allowed(role peer_role,
                                    std::string_view type) const noexcept {
  if (peer_role == role::host) {
    return true;
  }
  return std::find(worker_allowlist_.begin(), worker_allowlist_.end(),
                   type) != worker_allowlist_.end();
}

bool default_authorizer::is_event_allowed(
    role peer_role, std::string_view type) const noexcept {
  if (peer_role == role::host) {
    return true;
  }
  return std::find(worker_event_allowlist_.begin(),
                   worker_event_allowlist_.end(),
                   type) != worker_event_allowlist_.end();
}

}  // namespace qcore::ipc
