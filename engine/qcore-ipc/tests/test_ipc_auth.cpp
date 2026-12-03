// GTest suite for qcore::ipc auth (Phase 04, Step 1). Pins the
// deterministic token source, constant-time token equality, and the
// per-role authorizer (host = all, worker = allowlist only).
#include "gtest/gtest.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "qcore/ipc/auth.hpp"
#include "qcore/ipc/protocol.hpp"

namespace {

using namespace qcore::ipc;

TEST(AuthTokenSource, DefaultTokenIsZeroToThirtyOne) {
  const session_token token = deterministic_token_source::default_token();
  ASSERT_EQ(token.size(), kSessionTokenBytes);
  for (std::size_t i = 0; i < token.size(); ++i) {
    EXPECT_EQ(token[i], static_cast<std::uint8_t>(i));
  }
}

TEST(AuthTokenSource, ReturnsSameTokenEveryTime) {
  deterministic_token_source source;
  const auto first = source.next_token();
  const auto second = source.next_token();
  ASSERT_TRUE(first.has_value());
  ASSERT_TRUE(second.has_value());
  const session_token& first_token = first.value();
  const session_token& second_token = second.value();
  EXPECT_TRUE(tokens_equal(first_token, second_token));
  EXPECT_TRUE(tokens_equal(first_token,
                           deterministic_token_source::default_token()));
}

TEST(AuthTokenSource, CustomToken) {
  session_token custom{};
  custom.fill(0x7E);
  deterministic_token_source source(custom);
  const auto token = source.next_token();
  ASSERT_TRUE(token.has_value());
  const session_token& got = token.value();
  EXPECT_TRUE(tokens_equal(got, custom));
  EXPECT_FALSE(tokens_equal(got,
                            deterministic_token_source::default_token()));
}

// Regression guard: deterministic_token_source must link cleanly (ctor,
// default_token, next_token, vtable/typeinfo) when test targets (with
// QASSIMZ_TESTING) link against the production qcore-ipc library (built
// without QASSIMZ_TESTING).
TEST(AuthTokenSource, DeterministicTokenSourceLinksThroughBaseInterface) {
  std::unique_ptr<token_source> base =
      std::make_unique<deterministic_token_source>();
  const auto got = base->next_token();
  ASSERT_TRUE(got.has_value());
  EXPECT_TRUE(tokens_equal(got.value(),
                           deterministic_token_source::default_token()));
}

TEST(AuthTokensEqual, EqualAndUnequal) {
  const session_token a = deterministic_token_source::default_token();
  session_token b = a;
  EXPECT_TRUE(tokens_equal(a, b));
  b[0] = static_cast<std::uint8_t>(b[0] ^ 0x01);
  EXPECT_FALSE(tokens_equal(a, b));
  b = a;
  b[kSessionTokenBytes - 1] =
      static_cast<std::uint8_t>(b[kSessionTokenBytes - 1] ^ 0x80);
  EXPECT_FALSE(tokens_equal(a, b));
}

TEST(AuthAuthorizer, HostMayCallEverything) {
  const default_authorizer auth;
  EXPECT_TRUE(auth.is_allowed(role::host, "worker.echo"));
  EXPECT_TRUE(auth.is_allowed(role::host, "host.secret"));
  EXPECT_TRUE(auth.is_allowed(role::host, ""));
  EXPECT_TRUE(auth.is_allowed(role::host, "anything.at.all"));
}

TEST(AuthAuthorizer, WorkerAllowlist) {
  const default_authorizer auth({"worker.echo", "worker.ping"});
  EXPECT_TRUE(auth.is_allowed(role::worker, "worker.echo"));
  EXPECT_TRUE(auth.is_allowed(role::worker, "worker.ping"));
  EXPECT_FALSE(auth.is_allowed(role::worker, "worker.secret"));
  EXPECT_FALSE(auth.is_allowed(role::worker, "host.shutdown"));
  EXPECT_FALSE(auth.is_allowed(role::worker, ""));
}

TEST(AuthAuthorizer, WorkerEmptyAllowlistDeniesAll) {
  const default_authorizer auth;
  EXPECT_FALSE(auth.is_allowed(role::worker, "worker.echo"));
  EXPECT_FALSE(auth.is_allowed(role::worker, "host.ping"));
}

TEST(AuthAuthorizer, SameTypeDiffersByRole) {
  const default_authorizer auth({"worker.echo"});
  // The host may call it (host = all); the worker may call it only
  // because it is allowlisted; a non-allowlisted type splits them.
  EXPECT_TRUE(auth.is_allowed(role::host, "worker.echo"));
  EXPECT_TRUE(auth.is_allowed(role::worker, "worker.echo"));
  EXPECT_TRUE(auth.is_allowed(role::host, "host.shutdown"));
  EXPECT_FALSE(auth.is_allowed(role::worker, "host.shutdown"));
}

// IPC-01: events have their own worker allowlist. Listing a type for
// requests does NOT authorize it as an event, and vice versa.
TEST(DefaultAuthorizer, EventAllowlistIsSeparate) {
  const default_authorizer auth({"worker.echo"}, {"worker.event"});
  EXPECT_TRUE(auth.is_event_allowed(role::host, "anything.at.all"));
  EXPECT_TRUE(auth.is_event_allowed(role::worker, "worker.event"));
  EXPECT_FALSE(auth.is_event_allowed(role::worker, "worker.echo"));
  EXPECT_FALSE(auth.is_event_allowed(role::worker, ""));
  EXPECT_TRUE(auth.is_allowed(role::worker, "worker.echo"));
  EXPECT_FALSE(auth.is_allowed(role::worker, "worker.event"));
}

TEST(DefaultAuthorizer, WorkerEventsDeniedByDefault) {
  const default_authorizer auth({"worker.echo"});
  EXPECT_FALSE(auth.is_event_allowed(role::worker, "worker.echo"));
  EXPECT_TRUE(auth.is_event_allowed(role::host, "worker.echo"));
}

}  // namespace
