// qcore::security DPAPI envelope & Credential Manager tests (Phase 05 PR 2).
// Portable tests verify envelope validation and credential target-name rules
// on both Linux and Windows; Windows integration tests verify live DPAPI
// CurrentUser round-trip, tamper/wrong-entropy/truncation rejection, and
// Windows Credential Manager store/load/erase including Arabic target names.
#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "qcore/error.hpp"
#include "qcore/security/credential_store.hpp"
#include "qcore/security/crypto.hpp"
#include "qcore/security/dpapi.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/secret_buffer.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincred.h>
#endif

namespace {

using qcore::security::build_credential_target_name;
using qcore::security::constant_time_equal;
using qcore::security::credential_erase;
using qcore::security::credential_load;
using qcore::security::credential_store;
using qcore::security::dpapi_protect;
using qcore::security::dpapi_unprotect;
using qcore::security::kDpapiDefaultEntropyId;
using qcore::security::kDpapiEnvelopeHeaderBytes;
using qcore::security::parse_dpapi_envelope;
using qcore::security::secret_buffer;

TEST(SecurityDpapiEnvelopeTest, RejectsMalformedAndTruncatedEnvelopes) {
  // Empty and header-only (no ciphertext)
  EXPECT_EQ(parse_dpapi_envelope({}).error().code,
            qcore::security::errors::kSecurityEnvelopeInvalid);
  const std::array<std::uint8_t, 8> header_only{
      'Q', 'S', 'E', 'C', 1U, 1U, 0U, 0U};
  EXPECT_EQ(parse_dpapi_envelope(header_only).error().code,
            qcore::security::errors::kSecurityEnvelopeInvalid);

  // Valid minimal envelope parses cleanly
  const std::array<std::uint8_t, 10> valid{
      'Q', 'S', 'E', 'C', 1U, 1U, 0U, 0U, 0xAB, 0xCD};
  const auto parsed = parse_dpapi_envelope(valid);
  ASSERT_TRUE(parsed.has_value());
  EXPECT_EQ(parsed.value().version, 1U);
  EXPECT_EQ(parsed.value().entropy_id, 1U);
  EXPECT_EQ(parsed.value().ciphertext.size(), 2U);

  // Bad magic
  auto bad_magic = valid;
  bad_magic[0] = 'X';
  EXPECT_EQ(dpapi_unprotect(bad_magic).error().code,
            qcore::security::errors::kSecurityEnvelopeInvalid);

  // Unsupported version
  auto bad_version = valid;
  bad_version[4] = 99U;
  EXPECT_EQ(dpapi_unprotect(bad_version).error().code,
            qcore::security::errors::kSecurityEnvelopeInvalid);

  // Unknown entropy_id
  auto bad_entropy = valid;
  bad_entropy[5] = 0U;
  EXPECT_EQ(dpapi_unprotect(bad_entropy).error().code,
            qcore::security::errors::kSecurityEnvelopeInvalid);
  bad_entropy[5] = 250U;
  EXPECT_EQ(dpapi_unprotect(bad_entropy).error().code,
            qcore::security::errors::kSecurityEnvelopeInvalid);

  // Non-zero reserved bytes
  auto bad_reserved = valid;
  bad_reserved[6] = 1U;
  EXPECT_EQ(dpapi_unprotect(bad_reserved).error().code,
            qcore::security::errors::kSecurityEnvelopeInvalid);
}

// SEC-08 (defect sweep Commit 5c): CryptUnprotectData failures are
// classified — user mismatch and unavailable master key are access
// denied with distinct messages; NTE_BAD_DATA is corruption/tamper.
TEST(SecurityDpapiEnvelopeTest, DpapiCorruptVsMismatchError) {
  using qcore::security::detail::classify_dpapi_unprotect_error;
  using qcore::security::detail::dpapi_unprotect_failure;
  EXPECT_EQ(classify_dpapi_unprotect_error(5U),
            dpapi_unprotect_failure::user_mismatch);
  EXPECT_EQ(classify_dpapi_unprotect_error(0x8009000BU),
            dpapi_unprotect_failure::key_unavailable);
  EXPECT_EQ(classify_dpapi_unprotect_error(0x80090016U),
            dpapi_unprotect_failure::key_unavailable);
  EXPECT_EQ(classify_dpapi_unprotect_error(0x80092004U),
            dpapi_unprotect_failure::key_unavailable);
  EXPECT_EQ(classify_dpapi_unprotect_error(13U),
            dpapi_unprotect_failure::corrupt_or_tampered);
  EXPECT_EQ(classify_dpapi_unprotect_error(0x80090005U),
            dpapi_unprotect_failure::corrupt_or_tampered);
  EXPECT_EQ(classify_dpapi_unprotect_error(87U),
            dpapi_unprotect_failure::other);
  EXPECT_EQ(classify_dpapi_unprotect_error(0U),
            dpapi_unprotect_failure::other);
}

// SEC-09: the adopted blob-size limit is pinned at the CredWriteW
// hard limit (CRED_MAX_CREDENTIAL_BLOB_SIZE == 512).
TEST(SecurityCredentialStoreTest, MaxSecretBytesPinnedAtCredWriteLimit) {
  EXPECT_EQ(qcore::security::kMaxCredentialSecretBytes, 512U);
}

TEST(SecurityCredentialStoreTest, TargetNameValidationEnforcesPrefixAndSafety) {
  const auto ok_target = build_credential_target_name("api/token-1");
  ASSERT_TRUE(ok_target.has_value());
  EXPECT_EQ(ok_target.value(), "QASSIMZ/api/token-1");

  // Arabic UTF-8 purpose is accepted.
  const std::string arabic_purpose = "token-\xD8\xA7\xD9\x84\xD9\x85\xD9\x81\xD8\xAA\xD8\xA7\xD8\xAD";
  const auto arabic_target = build_credential_target_name(arabic_purpose);
  ASSERT_TRUE(arabic_target.has_value());
  EXPECT_EQ(arabic_target.value(), "QASSIMZ/" + arabic_purpose);

  EXPECT_EQ(build_credential_target_name("").error().code,
            qcore::errors::kInvalidArgument);
  EXPECT_EQ(build_credential_target_name("../escape").error().code,
            qcore::errors::kInvalidArgument);
  EXPECT_EQ(build_credential_target_name("bad\\slash").error().code,
            qcore::errors::kInvalidArgument);
  EXPECT_EQ(build_credential_target_name("bad\nline").error().code,
            qcore::errors::kInvalidArgument);
  const std::string too_long(129U, 'a');
  EXPECT_EQ(build_credential_target_name(too_long).error().code,
            qcore::errors::kInvalidArgument);
}

#ifdef _WIN32

struct cred_cleanup_guard {
  std::string purpose;
  explicit cred_cleanup_guard(std::string p) : purpose(std::move(p)) {}
  ~cred_cleanup_guard() noexcept {
    try {
      static_cast<void>(credential_erase(purpose));
    } catch (...) {
      std::fprintf(stderr, "cred_cleanup_guard: cleanup threw an exception\n");
    }
  }
  cred_cleanup_guard(const cred_cleanup_guard&) = delete;
  cred_cleanup_guard& operator=(const cred_cleanup_guard&) = delete;
  cred_cleanup_guard(cred_cleanup_guard&&) = delete;
  cred_cleanup_guard& operator=(cred_cleanup_guard&&) = delete;
};

TEST(SecurityDpapiTest, RoundTripAndCorruptionDetection) {
  const std::array<std::uint8_t, 16> plain{
      0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
      0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF, 0x00};

  auto protected_res = dpapi_protect(plain, kDpapiDefaultEntropyId);
  ASSERT_TRUE(protected_res.has_value()) << protected_res.error().to_string();
  const std::vector<std::uint8_t> envelope =
      std::move(protected_res).take_value();
  ASSERT_GT(envelope.size(), kDpapiEnvelopeHeaderBytes);

  auto unprotected_res = dpapi_unprotect(envelope);
  ASSERT_TRUE(unprotected_res.has_value())
      << unprotected_res.error().to_string();
  const secret_buffer recovered = std::move(unprotected_res).take_value();
  EXPECT_TRUE(constant_time_equal(recovered.bytes(), plain));

  // Tampered ciphertext byte must fail decryption.
  std::vector<std::uint8_t> tampered = envelope;
  tampered.back() = static_cast<std::uint8_t>(tampered.back() ^ 0xFFU);
  const auto tampered_res = dpapi_unprotect(tampered);
  ASSERT_FALSE(tampered_res.has_value());
  EXPECT_EQ(tampered_res.error().code,
            qcore::security::errors::kSecurityDpapiFailed);

  // Wrong entropy_id (valid slot 2, but encrypted with slot 1) must fail.
  std::vector<std::uint8_t> wrong_entropy = envelope;
  wrong_entropy[5] = 2U;
  const auto wrong_entropy_res = dpapi_unprotect(wrong_entropy);
  ASSERT_FALSE(wrong_entropy_res.has_value());
  EXPECT_EQ(wrong_entropy_res.error().code,
            qcore::security::errors::kSecurityDpapiFailed);

  // Truncated ciphertext must fail.
  std::vector<std::uint8_t> truncated(envelope.begin(),
                                      envelope.begin() +
                                          static_cast<std::ptrdiff_t>(
                                              kDpapiEnvelopeHeaderBytes + 4U));
  const auto truncated_res = dpapi_unprotect(truncated);
  ASSERT_FALSE(truncated_res.has_value());
  EXPECT_EQ(truncated_res.error().code,
            qcore::security::errors::kSecurityDpapiFailed);
  // SEC-08: tampering is reported as corruption, distinctly worded.
  EXPECT_NE(tampered_res.error().message.find("corrupt or tampered"),
            std::string::npos);
}

// SEC-08: empty plaintext round-trips (protect succeeds, unprotect
// returns an empty secret_buffer).
TEST(SecurityDpapiTest, EmptyPlaintextRoundTrips) {
  const auto protected_res =
      dpapi_protect(std::span<const std::uint8_t>{}, kDpapiDefaultEntropyId);
  ASSERT_TRUE(protected_res.has_value()) << protected_res.error().to_string();
  const auto unprotected_res = dpapi_unprotect(protected_res.value());
  ASSERT_TRUE(unprotected_res.has_value())
      << unprotected_res.error().to_string();
  EXPECT_EQ(unprotected_res.value().size(), 0U);
}

// SEC-09: the adopted Persist value and the 512-byte boundary are
// pinned behaviorally — 512 bytes store fine, 513 are rejected
// locally, and the stored credential persists LOCAL_MACHINE.
TEST(SecurityCredentialStoreTest, PersistAndSizeLimitPinned) {
  const std::string purpose =
      "test-persist-" + std::to_string(::GetCurrentProcessId());
  const std::vector<std::uint8_t> max_secret(
      qcore::security::kMaxCredentialSecretBytes, 0xA5U);
  auto max_buffer = secret_buffer::from_bytes(max_secret);
  ASSERT_TRUE(max_buffer.has_value());
  const auto stored =
      credential_store(purpose, std::move(max_buffer).take_value());
  ASSERT_TRUE(stored.has_value()) << stored.error().to_string();

  const auto target = build_credential_target_name(purpose);
  ASSERT_TRUE(target.has_value());
  std::wstring wide_target(target.value().begin(), target.value().end());
  PCREDENTIALW raw_cred = nullptr;
  ASSERT_NE(::CredReadW(wide_target.c_str(), CRED_TYPE_GENERIC, 0, &raw_cred),
            FALSE);
  if (raw_cred == nullptr) {
    ADD_FAILURE() << "CredReadW succeeded without returning a credential";
  } else {
    EXPECT_EQ(raw_cred->Persist,
              static_cast<DWORD>(CRED_PERSIST_LOCAL_MACHINE));
    ::CredFree(raw_cred);
  }

  std::vector<std::uint8_t> over_secret(
      qcore::security::kMaxCredentialSecretBytes + 1U, 0x5AU);
  auto over_buffer = secret_buffer::from_bytes(over_secret);
  ASSERT_TRUE(over_buffer.has_value());
  const auto over = credential_store(purpose, std::move(over_buffer).take_value());
  ASSERT_FALSE(over.has_value());
  EXPECT_EQ(over.error().code, qcore::errors::kInvalidArgument);

  EXPECT_TRUE(credential_erase(purpose).has_value());
}

// Coverage boundary (Phase 06 Step 4): this round-trip runs under
// whatever token the test process has. GitHub-hosted Windows
// runners execute as an administrator, so a NON-ADMIN Credential
// Manager run is UNCOVERED on CI — it is a manual owner-PC smoke
// item (Phase 05 §9), declared here rather than silently assumed.
// The code path itself is token-agnostic (CredWriteW/CredReadW on
// the current user's credential set); what CI cannot prove is the
// standard-user profile behavior.
TEST(SecurityCredentialStoreTest, StoreLoadEraseRoundTripAndArabicTarget) {
  const std::string pid_str = std::to_string(::GetCurrentProcessId());
  const std::string purpose = "test-cred-" + pid_str;
  cred_cleanup_guard cleanup(purpose);

  // Ensure missing target returns kNotFound.
  static_cast<void>(credential_erase(purpose));
  const auto missing = credential_load(purpose);
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code, qcore::errors::kNotFound);

  const std::array<std::uint8_t, 12> secret_raw{
      't', 'o', 'k', 'e', 'n', '-', 's', 'e', 'c', 'r', 'e', 't'};
  auto made = secret_buffer::from_bytes(secret_raw);
  ASSERT_TRUE(made.has_value());
  const secret_buffer secret = std::move(made).take_value();

  const auto stored = credential_store(purpose, secret);
  ASSERT_TRUE(stored.has_value()) << stored.error().to_string();

  auto loaded = credential_load(purpose);
  ASSERT_TRUE(loaded.has_value()) << loaded.error().to_string();
  const secret_buffer got = std::move(loaded).take_value();
  EXPECT_TRUE(constant_time_equal(got.bytes(), secret_raw));

  const auto erased = credential_erase(purpose);
  ASSERT_TRUE(erased.has_value()) << erased.error().to_string();
  EXPECT_EQ(credential_load(purpose).error().code, qcore::errors::kNotFound);

  // Arabic UTF-8 target name round-trip.
  const std::string arabic_purpose =
      "test-\xD8\xA7\xD9\x84\xD8\xA7\xD8\xAE\xD8\xAA\xD8\xA8\xD8\xA7\xD8\xB1-" +
      pid_str;
  cred_cleanup_guard arabic_cleanup(arabic_purpose);
  ASSERT_TRUE(credential_store(arabic_purpose, secret).has_value());
  auto arabic_loaded = credential_load(arabic_purpose);
  ASSERT_TRUE(arabic_loaded.has_value()) << arabic_loaded.error().to_string();
  const secret_buffer arabic_got = std::move(arabic_loaded).take_value();
  EXPECT_TRUE(constant_time_equal(arabic_got.bytes(), secret_raw));
}

#endif  // _WIN32

}  // namespace
