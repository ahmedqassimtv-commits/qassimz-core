// qcore::ipc auth implementation (Phase 4, Step 1: pure logic).
#ifdef QASSIMZ_TESTING
#error "qcore-ipc library must not be built with QASSIMZ_TESTING"
#endif

#include "qcore/ipc/auth.hpp"

#include <algorithm>
#include <atomic>

#include "qcore/security/crypto.hpp"
#include "qcore/security/secret_buffer.hpp"

namespace qcore::ipc {

namespace {
// D-46 proof counter: incremented by every wipe_session_token call
// so the QASSIMZ_TESTING seam can prove production wipes ran.
// Always compiled (see the guard story on the seam declaration
// in auth.hpp): this TU must never carry QASSIMZ_TESTING, so the
// counter and wipe_session_token_count_for_test below cannot be
// guarded without breaking the test link.
std::atomic<std::uint64_t> g_wipe_session_token_count{0};
}  // namespace

void wipe_session_token(session_token& token) noexcept {
  qcore::security::secure_zero(token.data(), token.size());
  g_wipe_session_token_count.fetch_add(1, std::memory_order_relaxed);
}

std::uint64_t wipe_session_token_count_for_test() noexcept {
  return g_wipe_session_token_count.load(std::memory_order_relaxed);
}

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
