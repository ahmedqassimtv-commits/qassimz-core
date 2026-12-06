// qcore::ipc auth — session tokens and per-role authorization
// (Phase 4, Step 1: pure logic).
//
// The session token is 32 raw bytes exchanged in the handshake payload.
// The token_source produces the token the local side expects the peer to
// present; the production source (Step 2, BCryptGenRandom on Windows) is
// NOT in this pure layer — tests use deterministic_token_source, and both
// ends of a test channel share one fixed token.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/ipc/protocol.hpp"
#include "qcore/result.hpp"

namespace qcore::ipc {

using session_token = std::array<std::uint8_t, kSessionTokenBytes>;

// Produces the session token for this side. The same token must be
// returned for the whole session (the peer presents the token it was
// given out-of-band; the channel compares against this value).
//
// D-46: next_token returns the token BY VALUE — the caller owns that
// copy and must wipe it with wipe_session_token once it has been
// stored or consumed. A session_token is a plain array: moving it
// copies the bytes and leaves the source intact, so every by-value
// hand-off leaves a live copy behind until it is wiped.
class token_source {
 public:
  token_source() = default;
  token_source(const token_source&) = delete;
  token_source& operator=(const token_source&) = delete;
  token_source(token_source&&) = delete;
  token_source& operator=(token_source&&) = delete;
  virtual ~token_source() = default;
  virtual qcore::result<session_token> next_token() = 0;
};

#ifdef QASSIMZ_TESTING
// Test/seeded source: always returns the token given at construction.
// The default token is the byte sequence 0x00..0x1F.
//
// IPC-05 (BREAKING CHANGE): this class exists ONLY in test builds.
// A fixed, publicly known session token must never be reachable
// from production code, so the class and default_token() are gated
// behind QASSIMZ_TESTING (defined for test targets only).
// Production code uses cng_token_source (BCryptGenRandom).
//
// Defined inline in the header so test targets (compiled with
// QASSIMZ_TESTING) link cleanly against the production qcore-ipc
// library (compiled without QASSIMZ_TESTING).
class deterministic_token_source : public token_source {
 public:
  inline explicit deterministic_token_source(
      session_token token = default_token())
      : token_(token) {}

  inline qcore::result<session_token> next_token() override {
    return qcore::result<session_token>::ok(token_);
  }

  inline static session_token default_token() {
    session_token token{};
    for (std::size_t i = 0; i < token.size(); ++i) {
      token[i] = static_cast<std::uint8_t>(i);
    }
    return token;
  }

 private:
  session_token token_;
};
#endif  // QASSIMZ_TESTING

// Constant-time equality (no early exit): token bytes must never leak
// through timing.
bool tokens_equal(const session_token& a, const session_token& b) noexcept;

// D-46: zero a session_token copy the caller owns (see token_source).
// Implemented with secure_zero (channel.cpp) so the stores cannot
// be optimized away; the token stays engaged-but-zeroed, so
// callers reset their optional after. Every production hand-off of
// a by-value token copy goes through this wipe.
void wipe_session_token(session_token& token) noexcept;

#ifdef QASSIMZ_TESTING
// TEST ONLY declaration — D-46 proof seam: how many times
// wipe_session_token has run. Lets the D-46 test fail if a
// production wipe call is removed (the wiped bytes themselves
// are not observable).
//
// Guard story (C5a): only this declaration is test-only. The
// counter and its definition in auth.cpp are ALWAYS compiled,
// because the qcore-ipc library must never be built with
// QASSIMZ_TESTING (auth.cpp #errors on it): test targets define
// the macro and link the production library, so guarding the
// definition would leave this declaration dangling at link
// time (the run #188 shape). The always-compiled cost is one
// relaxed atomic increment per wipe. Declaration guarded +
// definition unguarded is the consistent pairing here: the
// definition is compiled in every configuration where this
// declaration is visible.
std::uint64_t wipe_session_token_count_for_test() noexcept;
#endif

// The role of the PEER process, used to authorize its incoming requests.
enum class role : std::uint8_t { host, worker };

// Maps a peer role to the request types it may call.
class authorizer {
 public:
  authorizer() = default;
  authorizer(const authorizer&) = delete;
  authorizer& operator=(const authorizer&) = delete;
  authorizer(authorizer&&) = delete;
  authorizer& operator=(authorizer&&) = delete;
  virtual ~authorizer() = default;
  virtual bool is_allowed(role peer_role,
                          std::string_view type) const noexcept = 0;
  // Whether the peer may SEND an event of this type (IPC-01). Events
  // are authorized separately from requests: the default delegates to
  // is_allowed so existing authorizers keep one policy, while
  // default_authorizer overrides it with a dedicated event allowlist.
  virtual bool is_event_allowed(role peer_role,
                                std::string_view type) const noexcept {
    return is_allowed(peer_role, type);
  }
};

// The host role may call every type; the worker role may call only its
// allowlist (empty by default: a worker may call nothing). Events have
// their own worker allowlist (also empty by default: a worker may
// send no events until one is listed); the host may send every event.
class default_authorizer : public authorizer {
 public:
  explicit default_authorizer(
      std::vector<std::string> worker_allowlist = {},
      std::vector<std::string> worker_event_allowlist = {});
  bool is_allowed(role peer_role,
                  std::string_view type) const noexcept override;
  bool is_event_allowed(role peer_role,
                        std::string_view type) const noexcept override;

 private:
  std::vector<std::string> worker_allowlist_;
  std::vector<std::string> worker_event_allowlist_;
};

}  // namespace qcore::ipc
