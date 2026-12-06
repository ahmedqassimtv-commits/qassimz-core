// qcore::security Ed25519 signature & rollback guard tests (Phase 05 PR 2,
// hardened in Commit 5a: SEC-05, SEC-06).
// Runs on both Linux and Windows using libsodium via signature_test_seam.hpp.
#include <array>
#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "qcore/error.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/signature.hpp"
#include "signature_test_seam.hpp"

namespace {

using qcore::security::ed25519_signature;
using qcore::security::in_memory_rollback_guard;
using qcore::security::is_production_signing_key_configured;
using qcore::security::signed_payload_request;
using qcore::security::verify_and_commit_pinned_payload;
using qcore::security::verify_pinned_payload;
using qcore::security::testing::generate_test_keypair;
using qcore::security::testing::sign_test_payload;
using qcore::security::testing::test_keypair;
using qcore::security::testing::verify_and_commit_with_test_key;
using qcore::security::testing::verify_payload_with_test_key;

TEST(SecuritySignatureTest, ProductionPinnedKeysAreConfigured) {
  // SEC-05 ceremony completed 2026-12-04: both public keys are
  // pinned. The arrays are fixed 32-byte types, so length is a
  // compile-time property; here we check configuration state and
  // that foreign (test-key) signatures are rejected.
  EXPECT_TRUE(is_production_signing_key_configured());
  EXPECT_TRUE(qcore::security::is_revocation_key_configured());

  test_keypair keys;
  ASSERT_TRUE(generate_test_keypair(keys));
  const std::array<std::uint8_t, 4> payload{1, 2, 3, 4};
  auto sig_res = sign_test_payload(keys, "manifest", 1ULL, payload);
  ASSERT_TRUE(sig_res.has_value());
  const ed25519_signature sig = std::move(sig_res).take_value();

  in_memory_rollback_guard guard;
  const signed_payload_request req{"manifest", payload, sig, 1ULL};

  // The pinned production key does not match the test key, so the
  // production API rejects the signature and never applies it.
  const auto verified = verify_pinned_payload(req, guard);
  ASSERT_FALSE(verified.has_value());
  EXPECT_EQ(verified.error().code,
            qcore::security::errors::kSecuritySignatureInvalid);

  bool applied = false;
  const auto committed =
      verify_and_commit_pinned_payload(req, guard, [&applied] {
        applied = true;
        return qcore::result<void>::ok();
      });
  ASSERT_FALSE(committed.has_value());
  EXPECT_EQ(committed.error().code,
            qcore::security::errors::kSecuritySignatureInvalid);
  EXPECT_FALSE(applied);
}

TEST(SecuritySignatureTest, ValidSignatureAndMonotonicVersionsSucceed) {
  test_keypair keys;
  ASSERT_TRUE(generate_test_keypair(keys));
  const std::vector<std::uint8_t> payload{'h', 'e', 'l', 'l', 'o'};
  in_memory_rollback_guard guard;

  auto sig1_res = sign_test_payload(keys, "update-manifest", 1ULL, payload);
  ASSERT_TRUE(sig1_res.has_value());
  const ed25519_signature sig1 = std::move(sig1_res).take_value();
  const signed_payload_request req1{"update-manifest", payload, sig1, 1ULL};

  ASSERT_TRUE(
      verify_payload_with_test_key(req1, keys.public_key, guard).has_value());
  ASSERT_TRUE(guard.record_seen("update-manifest", 1ULL).has_value());

  auto sig2_res = sign_test_payload(keys, "update-manifest", 2ULL, payload);
  ASSERT_TRUE(sig2_res.has_value());
  const ed25519_signature sig2 = std::move(sig2_res).take_value();
  const signed_payload_request req2{"update-manifest", payload, sig2, 2ULL};
  EXPECT_TRUE(
      verify_payload_with_test_key(req2, keys.public_key, guard).has_value());
}

TEST(SecuritySignatureTest, TamperedPayloadSignatureDomainAndVersionRejected) {
  test_keypair keys;
  ASSERT_TRUE(generate_test_keypair(keys));
  const std::vector<std::uint8_t> payload{'p', 'a', 'y', 'l', 'o', 'a', 'd'};
  in_memory_rollback_guard guard;

  auto sig_res = sign_test_payload(keys, "config", 5ULL, payload);
  ASSERT_TRUE(sig_res.has_value());
  const ed25519_signature sig = std::move(sig_res).take_value();

  // Tampered payload
  std::vector<std::uint8_t> bad_payload = payload;
  bad_payload[0] ^= 0x01U;
  const auto tampered_payload = verify_payload_with_test_key(
      signed_payload_request{"config", bad_payload, sig, 5ULL}, keys.public_key,
      guard);
  ASSERT_FALSE(tampered_payload.has_value());
  EXPECT_EQ(tampered_payload.error().code,
            qcore::security::errors::kSecuritySignatureInvalid);

  // Tampered signature byte
  ed25519_signature bad_sig = sig;
  bad_sig[10] ^= 0x80U;
  const auto tampered_sig = verify_payload_with_test_key(
      signed_payload_request{"config", payload, bad_sig, 5ULL}, keys.public_key,
      guard);
  ASSERT_FALSE(tampered_sig.has_value());
  EXPECT_EQ(tampered_sig.error().code,
            qcore::security::errors::kSecuritySignatureInvalid);

  // Wrong signature length
  const std::array<std::uint8_t, 16> short_sig{};
  const auto short_res = verify_payload_with_test_key(
      signed_payload_request{"config", payload, short_sig, 5ULL},
      keys.public_key, guard);
  ASSERT_FALSE(short_res.has_value());
  EXPECT_EQ(short_res.error().code,
            qcore::security::errors::kSecuritySignatureInvalid);

  // Wrong domain (signed as "config", verified as "updater")
  const auto wrong_domain = verify_payload_with_test_key(
      signed_payload_request{"updater", payload, sig, 5ULL}, keys.public_key,
      guard);
  ASSERT_FALSE(wrong_domain.has_value());
  EXPECT_EQ(wrong_domain.error().code,
            qcore::security::errors::kSecuritySignatureInvalid);

  // Forged version number (signed for v5, presented as v6)
  const auto wrong_version = verify_payload_with_test_key(
      signed_payload_request{"config", payload, sig, 6ULL}, keys.public_key,
      guard);
  ASSERT_FALSE(wrong_version.has_value());
  EXPECT_EQ(wrong_version.error().code,
            qcore::security::errors::kSecuritySignatureInvalid);
}

TEST(SecuritySignatureTest, RollbackAndCrashBeforeApplyOrderingEnforced) {
  test_keypair keys;
  ASSERT_TRUE(generate_test_keypair(keys));
  const std::vector<std::uint8_t> payload{'v', '1', '0'};
  in_memory_rollback_guard guard;

  auto sig10_res = sign_test_payload(keys, "manifest", 10ULL, payload);
  ASSERT_TRUE(sig10_res.has_value());
  const ed25519_signature sig10 = std::move(sig10_res).take_value();
  const signed_payload_request req10{"manifest", payload, sig10, 10ULL};

  // Amendment 5: simulate a failure/crash INSIDE apply_fn. highest_seen MUST
  // already be persisted to 10 BEFORE apply_fn executes.
  std::uint64_t seen_inside_apply = 0;
  const auto commit_res = verify_and_commit_with_test_key(
      req10, keys.public_key, guard, [&guard, &seen_inside_apply] {
        const auto current = guard.highest_seen("manifest");
        if (current.has_value()) {
          seen_inside_apply = current.value();
        }
        return qcore::result<void>::err(qcore::make_error(
            qcore::errors::kIoError, "simulated mid-apply failure",
            "qcore.security.test"));
      });
  ASSERT_FALSE(commit_res.has_value());
  EXPECT_EQ(commit_res.error().code, qcore::errors::kIoError);
  EXPECT_EQ(seen_inside_apply, 10ULL);

  // Replaying version 10 (or older version 9) MUST be rejected by the rollback
  // guard even though apply_fn failed.
  const auto replay_same =
      verify_payload_with_test_key(req10, keys.public_key, guard);
  ASSERT_FALSE(replay_same.has_value());
  EXPECT_EQ(replay_same.error().code,
            qcore::security::errors::kSecurityRollbackRejected);

  auto sig9_res = sign_test_payload(keys, "manifest", 9ULL, payload);
  ASSERT_TRUE(sig9_res.has_value());
  const ed25519_signature sig9 = std::move(sig9_res).take_value();
  const auto replay_older = verify_payload_with_test_key(
      signed_payload_request{"manifest", payload, sig9, 9ULL}, keys.public_key,
      guard);
  ASSERT_FALSE(replay_older.has_value());
  EXPECT_EQ(replay_older.error().code,
            qcore::security::errors::kSecurityRollbackRejected);
}

TEST(SecuritySignatureTest, D40_VersionZeroIsInvalidArgumentNotRollback) {
  // D-40: version 0 is a malformed request (kInvalidArgument), not
  // a rollback attack; a genuine regression keeps the rollback code.
  test_keypair keys;
  ASSERT_TRUE(generate_test_keypair(keys));
  const std::vector<std::uint8_t> payload{'v', '0'};
  in_memory_rollback_guard guard;

  auto sig0_res = sign_test_payload(keys, "manifest", 0ULL, payload);
  ASSERT_TRUE(sig0_res.has_value());
  const ed25519_signature sig0 = std::move(sig0_res).take_value();
  const auto zero = verify_payload_with_test_key(
      signed_payload_request{"manifest", payload, sig0, 0ULL},
      keys.public_key, guard);
  ASSERT_FALSE(zero.has_value());
  EXPECT_EQ(zero.error().code, qcore::errors::kInvalidArgument);

  auto sig5_res = sign_test_payload(keys, "manifest", 5ULL, payload);
  ASSERT_TRUE(sig5_res.has_value());
  const ed25519_signature sig5 = std::move(sig5_res).take_value();
  ASSERT_TRUE(guard.record_seen("manifest", 5ULL).has_value());
  const auto regression = verify_payload_with_test_key(
      signed_payload_request{"manifest", payload, sig5, 5ULL},
      keys.public_key, guard);
  ASSERT_FALSE(regression.has_value());
  EXPECT_EQ(regression.error().code,
            qcore::security::errors::kSecurityRollbackRejected);

  // F-01: record_seen classifies version 0 the same way verify
  // does — malformed, not an attack — while a genuine regression
  // through record_seen keeps the rollback code.
  const auto record_zero = guard.record_seen("manifest", 0ULL);
  ASSERT_FALSE(record_zero.has_value());
  EXPECT_EQ(record_zero.error().code, qcore::errors::kInvalidArgument);
  const auto record_regression = guard.record_seen("manifest", 3ULL);
  ASSERT_FALSE(record_regression.has_value());
  EXPECT_EQ(record_regression.error().code,
            qcore::security::errors::kSecurityRollbackRejected);
}

TEST(SecuritySignatureTest, ConcurrentVerifyAndCommitAcceptsVersionExactlyOnce) {
  // SEC-06: verify + record_seen must be atomic under the guard's mutex so
  // concurrent callers presenting the same valid signed version cannot both
  // pass and invoke apply_fn.
  test_keypair keys;
  ASSERT_TRUE(generate_test_keypair(keys));
  const std::vector<std::uint8_t> payload{'c', 'o', 'n', 'c', 'u', 'r'};
  in_memory_rollback_guard guard;

  constexpr int kRounds = 16;
  constexpr int kThreads = 8;
  for (int round = 1; round <= kRounds; ++round) {
    const auto version = static_cast<std::uint64_t>(round);
    auto sig_res = sign_test_payload(keys, "manifest", version, payload);
    ASSERT_TRUE(sig_res.has_value());
    const ed25519_signature sig = std::move(sig_res).take_value();

    std::atomic<bool> start{false};
    std::atomic<int> successes{0};
    std::atomic<int> apply_calls{0};
    std::atomic<int> rollback_rejects{0};

    std::vector<std::thread> threads;
    threads.reserve(static_cast<std::size_t>(kThreads));
    for (int t = 0; t < kThreads; ++t) {
      threads.emplace_back([&]() {
        while (!start.load(std::memory_order_acquire)) {
          std::this_thread::yield();
        }
        const signed_payload_request req{"manifest", payload, sig, version};
        const auto res = verify_and_commit_with_test_key(
            req, keys.public_key, guard, [&apply_calls] {
              apply_calls.fetch_add(1, std::memory_order_relaxed);
              return qcore::result<void>::ok();
            });
        if (res.has_value()) {
          successes.fetch_add(1, std::memory_order_relaxed);
        } else if (res.error().code ==
                   qcore::security::errors::kSecurityRollbackRejected) {
          rollback_rejects.fetch_add(1, std::memory_order_relaxed);
        }
      });
    }
    start.store(true, std::memory_order_release);
    for (auto& th : threads) {
      th.join();
    }
    EXPECT_EQ(successes.load(), 1);
    EXPECT_EQ(apply_calls.load(), 1);
    EXPECT_EQ(rollback_rejects.load(), kThreads - 1);
    const auto seen = guard.highest_seen("manifest");
    ASSERT_TRUE(seen.has_value());
    EXPECT_EQ(seen.value(), version);
  }
}

// SEC-05 key-list behavior (Issue #25): rotation overlap, revoked
// keys, and the separate offline revocation key.
TEST(SecuritySignatureTest, SecondAcceptedKeyVerifies) {
  test_keypair first;
  test_keypair second;
  ASSERT_TRUE(generate_test_keypair(first));
  ASSERT_TRUE(generate_test_keypair(second));
  const std::vector<std::uint8_t> payload = {'p', 'a', 'y'};
  auto sig_res = sign_test_payload(second, "manifest", 1ULL, payload);
  ASSERT_TRUE(sig_res.has_value());
  const auto sig = std::move(sig_res).take_value();
  const signed_payload_request req{"manifest", payload, sig, 1ULL};
  in_memory_rollback_guard guard;
  const std::array<qcore::security::ed25519_public_key, 2> accepted{
      first.public_key, second.public_key};
  const std::array<qcore::security::ed25519_public_key, 0> revoked{};
  EXPECT_TRUE(qcore::security::detail::verify_payload_with_keys(
                  req,
                  qcore::security::detail::key_lists{accepted, revoked},
                  guard)
                  .has_value());
}

TEST(SecuritySignatureTest, UnpinnedKeySignatureRejectedByKeyList) {
  test_keypair pinned;
  test_keypair attacker;
  ASSERT_TRUE(generate_test_keypair(pinned));
  ASSERT_TRUE(generate_test_keypair(attacker));
  const std::vector<std::uint8_t> payload = {'p', 'a', 'y'};
  auto sig_res = sign_test_payload(attacker, "manifest", 1ULL, payload);
  ASSERT_TRUE(sig_res.has_value());
  const auto sig = std::move(sig_res).take_value();
  const signed_payload_request req{"manifest", payload, sig, 1ULL};
  in_memory_rollback_guard guard;
  const std::array<qcore::security::ed25519_public_key, 1> accepted{
      pinned.public_key};
  const std::array<qcore::security::ed25519_public_key, 0> revoked{};
  const auto res = qcore::security::detail::verify_payload_with_keys(
      req, qcore::security::detail::key_lists{accepted, revoked}, guard);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code,
            qcore::security::errors::kSecuritySignatureInvalid);
}

TEST(SecuritySignatureTest, RevokedKeyRejectedEvenWhenAccepted) {
  test_keypair keys;
  ASSERT_TRUE(generate_test_keypair(keys));
  const std::vector<std::uint8_t> payload = {'p', 'a', 'y'};
  auto sig_res = sign_test_payload(keys, "manifest", 1ULL, payload);
  ASSERT_TRUE(sig_res.has_value());
  const auto sig = std::move(sig_res).take_value();
  const signed_payload_request req{"manifest", payload, sig, 1ULL};
  in_memory_rollback_guard guard;
  const std::array<qcore::security::ed25519_public_key, 1> accepted{
      keys.public_key};
  const std::array<qcore::security::ed25519_public_key, 1> revoked{
      keys.public_key};
  const auto res = qcore::security::detail::verify_payload_with_keys(
      req, qcore::security::detail::key_lists{accepted, revoked}, guard);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code, qcore::security::errors::kSecurityKeyRevoked);
}

TEST(SecuritySignatureTest, RevocationVerifiesOnlyUnderRevocationKey) {
  test_keypair signing;
  test_keypair revocation;
  ASSERT_TRUE(generate_test_keypair(signing));
  ASSERT_TRUE(generate_test_keypair(revocation));
  const std::vector<std::uint8_t> payload = {'r', 'e', 'v'};

  // A signing-key signature on a revocation payload is rejected.
  auto bad_sig_res = sign_test_payload(signing, "revocation", 1ULL, payload);
  ASSERT_TRUE(bad_sig_res.has_value());
  const auto bad_sig = std::move(bad_sig_res).take_value();
  const signed_payload_request bad_req{"revocation", payload, bad_sig, 1ULL};
  in_memory_rollback_guard guard;
  const auto bad = qcore::security::detail::verify_revocation_with_key(
      bad_req, revocation.public_key, guard);
  ASSERT_FALSE(bad.has_value());
  EXPECT_EQ(bad.error().code,
            qcore::security::errors::kSecuritySignatureInvalid);

  // The revocation key's own signature verifies.
  auto good_sig_res =
      sign_test_payload(revocation, "revocation", 1ULL, payload);
  ASSERT_TRUE(good_sig_res.has_value());
  const auto good_sig = std::move(good_sig_res).take_value();
  const signed_payload_request good_req{"revocation", payload, good_sig,
                                        1ULL};
  EXPECT_TRUE(qcore::security::detail::verify_revocation_with_key(
                  good_req, revocation.public_key, guard)
                  .has_value());

  // A non-revocation payload type is refused by the revocation path.
  const signed_payload_request wrong_type{"manifest", payload, good_sig,
                                          1ULL};
  const auto wrong = qcore::security::detail::verify_revocation_with_key(
      wrong_type, revocation.public_key, guard);
  ASSERT_FALSE(wrong.has_value());
  EXPECT_EQ(wrong.error().code, qcore::errors::kInvalidArgument);
}

TEST(SecuritySignatureTest, PinnedPathRejectsTestKeySignature) {
  test_keypair keys;
  ASSERT_TRUE(generate_test_keypair(keys));
  const std::vector<std::uint8_t> payload = {'p', 'a', 'y'};
  auto sig_res = sign_test_payload(keys, "manifest", 1ULL, payload);
  ASSERT_TRUE(sig_res.has_value());
  const auto sig = std::move(sig_res).take_value();
  const signed_payload_request req{"manifest", payload, sig, 1ULL};
  in_memory_rollback_guard guard;
  // The production key is pinned, so a test-key signature is a
  // plain signature mismatch. Never accepted.
  const auto res = verify_pinned_payload(req, guard);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code,
            qcore::security::errors::kSecuritySignatureInvalid);
}

}  // namespace
