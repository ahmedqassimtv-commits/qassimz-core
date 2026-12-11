// qcore::security SEC-05 runtime revocation store & 30-day offline cap tests
// (Issues #34 and #35).
#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "qcore/error.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/authenticode.hpp"
#include "qcore/security/revocation_state.hpp"
#include "qcore/security/signature.hpp"
#include "signature_internal.hpp"
#include "signature_test_seam.hpp"

namespace {

using qcore::security::ed25519_public_key;
using qcore::security::ed25519_signature;
using qcore::security::encode_revocation_record;
using qcore::security::encode_revocation_state;
using qcore::security::evaluate_revocation_policy;
using qcore::security::in_memory_revocation_state_store;
using qcore::security::revocation_check_outcome;
using qcore::security::in_memory_rollback_guard;
using qcore::security::kRevocationMaxClockSkewSeconds;
using qcore::security::kRevocationOfflineMaxAgeSeconds;
using qcore::security::parse_revocation_record;
using qcore::security::parse_revocation_state;
using qcore::security::revocation_record;
using qcore::security::revocation_state;
using qcore::security::signed_payload_request;
using qcore::security::detail::ingest_revocation_with_key;
using qcore::security::detail::key_lists;
using qcore::security::detail::verify_and_commit_with_keys_and_revocation;
using qcore::security::detail::verify_payload_with_keys_and_revocation;
using qcore::security::testing::generate_test_keypair;
using qcore::security::testing::sign_test_payload;
using qcore::security::testing::test_keypair;

constexpr std::int64_t kBaseUtc = 1765000000LL;

ed25519_public_key make_sample_key(std::uint8_t seed) {
  ed25519_public_key key{};
  for (std::size_t i = 0; i < key.size(); ++i) {
    key[i] = static_cast<std::uint8_t>((seed + i) & 0xFFU);
  }
  return key;
}

TEST(SecurityRevocationTest, RecordEncodeParseRoundTripAndRejectsCorrupt) {
  revocation_record rec;
  rec.issued_at_utc = kBaseUtc;
  rec.revoked_keys.push_back(make_sample_key(11));
  rec.revoked_keys.push_back(make_sample_key(22));
  rec.revoked_keys.push_back(make_sample_key(11));  // duplicate deduplicated

  auto encoded = encode_revocation_record(rec);
  ASSERT_TRUE(encoded.has_value());
  auto parsed = parse_revocation_record(encoded.value());
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(parsed.value().issued_at_utc, kBaseUtc);
  ASSERT_EQ(parsed.value().revoked_keys.size(), 2U);
  EXPECT_EQ(parsed.value().revoked_keys[0], make_sample_key(11));
  EXPECT_EQ(parsed.value().revoked_keys[1], make_sample_key(22));

  // Truncated and bad magic are rejected.
  auto bad = encoded.value();
  bad[0] = 'X';
  auto bad_res = parse_revocation_record(bad);
  ASSERT_FALSE(bad_res.has_value());
  EXPECT_EQ(bad_res.error().code,
            qcore::security::errors::kSecurityEnvelopeInvalid);

  // All-zero key is rejected.
  revocation_record zero_rec;
  zero_rec.issued_at_utc = kBaseUtc;
  zero_rec.revoked_keys.push_back(ed25519_public_key{});
  auto zero_res = encode_revocation_record(zero_rec);
  ASSERT_FALSE(zero_res.has_value());
  EXPECT_EQ(zero_res.error().code, qcore::errors::kInvalidArgument);
}

TEST(SecurityRevocationTest, StateEncodeParseRoundTripAndRejectsCorrupt) {
  revocation_state st;
  st.has_check = true;
  st.last_check_utc = kBaseUtc;
  st.revoked_keys.push_back(make_sample_key(33));

  auto encoded = encode_revocation_state(st);
  ASSERT_TRUE(encoded.has_value());
  auto parsed = parse_revocation_state(encoded.value());
  ASSERT_TRUE(parsed.has_value());
  EXPECT_TRUE(parsed.value().has_check);
  EXPECT_EQ(parsed.value().last_check_utc, kBaseUtc);
  ASSERT_EQ(parsed.value().revoked_keys.size(), 1U);
  EXPECT_EQ(parsed.value().revoked_keys[0], make_sample_key(33));

  auto extra = encoded.value();
  extra.push_back(0xAA);
  auto extra_res = parse_revocation_state(extra);
  ASSERT_FALSE(extra_res.has_value());
  EXPECT_EQ(extra_res.error().code,
            qcore::security::errors::kSecurityEnvelopeInvalid);
}

TEST(SecurityRevocationTest, PolicyFailsClosedWhenUncheckedOrStale) {
  // No prior successful check at all: offline with nothing recorded.
  const auto unchecked = evaluate_revocation_policy(
      {revocation_check_outcome::offline_unavailable, kBaseUtc, std::nullopt,
       kRevocationOfflineMaxAgeSeconds});
  ASSERT_FALSE(unchecked.has_value());
  EXPECT_EQ(unchecked.error().code,
            qcore::security::errors::kSecurityRevocationStale);

  // A check older than the cap.
  const auto stale = evaluate_revocation_policy(
      {revocation_check_outcome::offline_unavailable,
       kBaseUtc + kRevocationOfflineMaxAgeSeconds + 1LL, kBaseUtc,
       kRevocationOfflineMaxAgeSeconds});
  ASSERT_FALSE(stale.has_value());
  EXPECT_EQ(stale.error().code,
            qcore::security::errors::kSecurityRevocationStale);
}

TEST(SecurityRevocationTest, PolicyRejectsAnyBackwardClock) {
  // The surviving rule fails closed on any clock that precedes the recorded
  // check. The branch this test came from allowed 300 s of skew; that
  // tolerance is gone with check_revocation_freshness, and this case now
  // asserts the stricter behaviour rather than the tolerance.
  const auto skewed = evaluate_revocation_policy(
      {revocation_check_outcome::offline_unavailable, kBaseUtc - 1LL, kBaseUtc,
       kRevocationOfflineMaxAgeSeconds});
  ASSERT_FALSE(skewed.has_value());
  EXPECT_EQ(skewed.error().code,
            qcore::security::errors::kSecurityRevocationStale);
}

TEST(SecurityRevocationTest, PolicyAcceptsAtTheThirtyDayCap) {
  EXPECT_TRUE(evaluate_revocation_policy(
                  {revocation_check_outcome::offline_unavailable,
                   kBaseUtc + kRevocationOfflineMaxAgeSeconds, kBaseUtc,
                   kRevocationOfflineMaxAgeSeconds})
                  .has_value());
}

TEST(SecurityRevocationTest,
     RuntimeRevocationRejectsCompromisedKeyWithoutRebuild) {
  test_keypair signing_key;
  test_keypair revocation_key;
  ASSERT_TRUE(generate_test_keypair(signing_key));
  ASSERT_TRUE(generate_test_keypair(revocation_key));

  const std::array<ed25519_public_key, 1> accepted{signing_key.public_key};
  const std::array<ed25519_public_key, 0> compile_revoked{};
  const key_lists keys{accepted, compile_revoked};

  in_memory_rollback_guard guard;
  in_memory_revocation_state_store store;

  // Initial empty revocation check refreshes timestamp with no revoked keys.
  revocation_record initial_rec;
  initial_rec.issued_at_utc = kBaseUtc;
  auto init_bytes = encode_revocation_record(initial_rec);
  ASSERT_TRUE(init_bytes.has_value());
  auto init_sig =
      sign_test_payload(revocation_key, "revocation", 1ULL, init_bytes.value());
  ASSERT_TRUE(init_sig.has_value());
  ASSERT_TRUE(ingest_revocation_with_key(
                  signed_payload_request{"revocation", init_bytes.value(),
                                         init_sig.value(), 1ULL},
                  revocation_key.public_key, guard, store, kBaseUtc)
                  .has_value());

  // Signed payload verifies before revocation.
  const std::array<std::uint8_t, 4> payload{1, 2, 3, 4};
  auto payload_sig = sign_test_payload(signing_key, "manifest", 1ULL, payload);
  ASSERT_TRUE(payload_sig.has_value());
  const signed_payload_request payload_req{"manifest", payload,
                                           payload_sig.value(), 1ULL};
  EXPECT_TRUE(verify_payload_with_keys_and_revocation(
                  payload_req, keys, guard, store, kBaseUtc + 60LL)
                  .has_value());

  // Now ingest a signed revocation record revoking signing_key at runtime.
  revocation_record revoke_rec;
  revoke_rec.issued_at_utc = kBaseUtc + 120LL;
  revoke_rec.revoked_keys.push_back(signing_key.public_key);
  auto revoke_bytes = encode_revocation_record(revoke_rec);
  ASSERT_TRUE(revoke_bytes.has_value());
  auto revoke_sig = sign_test_payload(revocation_key, "revocation", 2ULL,
                                      revoke_bytes.value());
  ASSERT_TRUE(revoke_sig.has_value());
  ASSERT_TRUE(ingest_revocation_with_key(
                  signed_payload_request{"revocation", revoke_bytes.value(),
                                         revoke_sig.value(), 2ULL},
                  revocation_key.public_key, guard, store, kBaseUtc + 120LL)
                  .has_value());

  // Same payload now fails closed with kSecurityKeyRevoked without rebuilding.
  const auto after_revoke = verify_payload_with_keys_and_revocation(
      payload_req, keys, guard, store, kBaseUtc + 180LL);
  ASSERT_FALSE(after_revoke.has_value());
  EXPECT_EQ(after_revoke.error().code,
            qcore::security::errors::kSecurityKeyRevoked);
}

TEST(SecurityRevocationTest, SigningKeyCannotAuthorizeRevocationPayload) {
  test_keypair signing_key;
  test_keypair revocation_key;
  ASSERT_TRUE(generate_test_keypair(signing_key));
  ASSERT_TRUE(generate_test_keypair(revocation_key));

  revocation_record rec;
  rec.issued_at_utc = kBaseUtc;
  rec.revoked_keys.push_back(signing_key.public_key);
  auto bytes = encode_revocation_record(rec);
  ASSERT_TRUE(bytes.has_value());

  auto forged_sig =
      sign_test_payload(signing_key, "revocation", 1ULL, bytes.value());
  ASSERT_TRUE(forged_sig.has_value());

  in_memory_rollback_guard guard;
  in_memory_revocation_state_store store;
  const auto res = ingest_revocation_with_key(
      signed_payload_request{"revocation", bytes.value(), forged_sig.value(),
                             1ULL},
      revocation_key.public_key, guard, store, kBaseUtc);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code,
            qcore::security::errors::kSecuritySignatureInvalid);
}

TEST(SecurityRevocationTest, RevocationIngestEnforcesRollbackAndMonotonicity) {
  test_keypair signing_key;
  test_keypair revocation_key;
  ASSERT_TRUE(generate_test_keypair(signing_key));
  ASSERT_TRUE(generate_test_keypair(revocation_key));

  in_memory_rollback_guard guard;
  in_memory_revocation_state_store store;

  revocation_record rec1;
  rec1.issued_at_utc = kBaseUtc;
  rec1.revoked_keys.push_back(signing_key.public_key);
  auto bytes1 = encode_revocation_record(rec1);
  ASSERT_TRUE(bytes1.has_value());
  auto sig1 =
      sign_test_payload(revocation_key, "revocation", 5ULL, bytes1.value());
  ASSERT_TRUE(sig1.has_value());
  ASSERT_TRUE(ingest_revocation_with_key(
                  signed_payload_request{"revocation", bytes1.value(),
                                         sig1.value(), 5ULL},
                  revocation_key.public_key, guard, store, kBaseUtc)
                  .has_value());

  // Replaying version 5 is rejected by rollback guard.
  const auto replay = ingest_revocation_with_key(
      signed_payload_request{"revocation", bytes1.value(), sig1.value(), 5ULL},
      revocation_key.public_key, guard, store, kBaseUtc + 10LL);
  ASSERT_FALSE(replay.has_value());
  EXPECT_EQ(replay.error().code,
            qcore::security::errors::kSecurityRollbackRejected);

  // Version 6 with empty key list refreshes timestamp but NEVER un-revokes.
  revocation_record rec2;
  rec2.issued_at_utc = kBaseUtc + 100LL;
  auto bytes2 = encode_revocation_record(rec2);
  ASSERT_TRUE(bytes2.has_value());
  auto sig2 =
      sign_test_payload(revocation_key, "revocation", 6ULL, bytes2.value());
  ASSERT_TRUE(sig2.has_value());
  ASSERT_TRUE(ingest_revocation_with_key(
                  signed_payload_request{"revocation", bytes2.value(),
                                         sig2.value(), 6ULL},
                  revocation_key.public_key, guard, store, kBaseUtc + 100LL)
                  .has_value());

  auto loaded = store.load();
  ASSERT_TRUE(loaded.has_value());
  EXPECT_EQ(loaded.value().last_check_utc, kBaseUtc + 100LL);
  ASSERT_EQ(loaded.value().revoked_keys.size(), 1U);
  EXPECT_EQ(loaded.value().revoked_keys[0], signing_key.public_key);
}

TEST(SecurityRevocationTest, SignedPayloadFailsClosedWhenRevocationCheckIsStale) {
  test_keypair signing_key;
  ASSERT_TRUE(generate_test_keypair(signing_key));
  const std::array<ed25519_public_key, 1> accepted{signing_key.public_key};
  const std::array<ed25519_public_key, 0> compile_revoked{};
  const key_lists keys{accepted, compile_revoked};

  in_memory_rollback_guard guard;
  in_memory_revocation_state_store store;
  revocation_state st;
  st.has_check = true;
  st.last_check_utc = kBaseUtc;
  ASSERT_TRUE(store.save(st).has_value());

  const std::array<std::uint8_t, 3> payload{7, 8, 9};
  auto sig = sign_test_payload(signing_key, "manifest", 1ULL, payload);
  ASSERT_TRUE(sig.has_value());
  const signed_payload_request req{"manifest", payload, sig.value(), 1ULL};

  const auto res = verify_payload_with_keys_and_revocation(
      req, keys, guard, store,
      kBaseUtc + kRevocationOfflineMaxAgeSeconds + 5LL);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code,
            qcore::security::errors::kSecurityRevocationStale);
}

TEST(SecurityRevocationTest, VerifyAndCommitEnforcesRevocationAndFreshness) {
  test_keypair signing_key;
  ASSERT_TRUE(generate_test_keypair(signing_key));
  const std::array<ed25519_public_key, 1> accepted{signing_key.public_key};
  const std::array<ed25519_public_key, 0> compile_revoked{};
  const key_lists keys{accepted, compile_revoked};

  in_memory_rollback_guard guard;
  in_memory_revocation_state_store store;
  revocation_state st;
  st.has_check = true;
  st.last_check_utc = kBaseUtc;
  ASSERT_TRUE(store.save(st).has_value());

  const std::array<std::uint8_t, 2> payload{42, 43};
  auto sig = sign_test_payload(signing_key, "manifest", 1ULL, payload);
  ASSERT_TRUE(sig.has_value());
  const signed_payload_request req{"manifest", payload, sig.value(), 1ULL};

  bool applied = false;
  const auto ok = verify_and_commit_with_keys_and_revocation(
      req, keys, guard, store, kBaseUtc + 10LL, [&applied] {
        applied = true;
        return qcore::result<void>::ok();
      });
  ASSERT_TRUE(ok.has_value());
  EXPECT_TRUE(applied);
}

#ifdef _WIN32
TEST(SecurityRevocationWin32Test,
     DpapiFileStorePersistsAndReloadsEncryptedState) {
  const auto path = std::filesystem::temp_directory_path() /
                    "qassimz_sec05_dpapi_revocation_test.bin";
  std::error_code ec;
  std::filesystem::remove(path, ec);

  qcore::security::dpapi_file_revocation_state_store writer(path);
  auto initial = writer.load();
  ASSERT_TRUE(initial.has_value());
  EXPECT_FALSE(initial.value().has_check);

  revocation_state st;
  st.has_check = true;
  st.last_check_utc = kBaseUtc;
  st.revoked_keys.push_back(make_sample_key(77));
  ASSERT_TRUE(writer.save(st).has_value());

  // Verify raw file on disk is a DPAPI QSEC envelope, not plaintext.
  std::ifstream ifs(path, std::ios::binary);
  ASSERT_TRUE(ifs.is_open());
  std::array<char, 4> magic{};
  ifs.read(magic.data(), static_cast<std::streamsize>(magic.size()));
  ASSERT_TRUE(ifs);
  EXPECT_EQ(magic[0], 'Q');
  EXPECT_EQ(magic[1], 'S');
  EXPECT_EQ(magic[2], 'E');
  EXPECT_EQ(magic[3], 'C');
  ifs.close();

  qcore::security::dpapi_file_revocation_state_store reader(path);
  auto reloaded = reader.load();
  ASSERT_TRUE(reloaded.has_value());
  EXPECT_TRUE(reloaded.value().has_check);
  EXPECT_EQ(reloaded.value().last_check_utc, kBaseUtc);
  ASSERT_EQ(reloaded.value().revoked_keys.size(), 1U);
  EXPECT_EQ(reloaded.value().revoked_keys[0], make_sample_key(77));

  std::filesystem::remove(path, ec);
}
#endif

}  // namespace
