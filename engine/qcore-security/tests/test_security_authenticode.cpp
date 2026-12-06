// qcore::security Authenticode verification & D2 revocation policy tests
// (Phase 05 PR 2).
// Portable tests exercise every branch of evaluate_revocation_policy (D2
// 30-day offline grace window and fail-closed edges). Windows tests verify
// WinVerifyTrust via open hFile against a signed Windows system binary
// (no custom Root CA assumption on CI), wrong-thumbprint rejection, tampered
// copy rejection, and unsigned file rejection.
#include <array>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "qcore/error.hpp"
#include "qcore/security/authenticode.hpp"
#include "qcore/security/crypto.hpp"
#include "qcore/security/errors.hpp"
#include "authenticode_internal.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <softpub.h>
#endif

namespace {

using qcore::security::authenticode_verify_options;
using qcore::security::evaluate_revocation_policy;
using qcore::security::extract_signer_sha256_thumbprint;
using qcore::security::in_memory_revocation_store;
using qcore::security::kDefaultRevocationOfflineMaxAgeSeconds;
using qcore::security::revocation_check_outcome;
using qcore::security::revocation_policy_input;
using qcore::security::sha256_digest;
using qcore::security::verify_authenticode_file;

TEST(SecurityAuthenticodePolicyTest, VerifiedAndRevokedOutcomes) {
  EXPECT_TRUE(evaluate_revocation_policy(revocation_policy_input{
                  revocation_check_outcome::verified_not_revoked, 1000000LL,
                  std::nullopt, kDefaultRevocationOfflineMaxAgeSeconds})
                  .has_value());

  const auto revoked = evaluate_revocation_policy(revocation_policy_input{
      revocation_check_outcome::revoked, 1000000LL, 999900LL,
      kDefaultRevocationOfflineMaxAgeSeconds});
  ASSERT_FALSE(revoked.has_value());
  EXPECT_EQ(revoked.error().code,
            qcore::security::errors::kSecurityAuthenticodeInvalid);
}

TEST(SecurityAuthenticodePolicyTest, OfflineGraceWindowEnforces30DayCap) {
  constexpr std::int64_t kNow = 1700000000LL;
  constexpr std::int64_t kOneDay = 24LL * 3600LL;

  // Offline within 10 days -> accepted (with warning logged).
  EXPECT_TRUE(evaluate_revocation_policy(revocation_policy_input{
                  revocation_check_outcome::offline_unavailable, kNow,
                  kNow - (10LL * kOneDay),
                  kDefaultRevocationOfflineMaxAgeSeconds})
                  .has_value());

  // Offline at exact 30-day boundary -> accepted.
  EXPECT_TRUE(evaluate_revocation_policy(revocation_policy_input{
                  revocation_check_outcome::offline_unavailable, kNow,
                  kNow - kDefaultRevocationOfflineMaxAgeSeconds,
                  kDefaultRevocationOfflineMaxAgeSeconds})
                  .has_value());

  // Offline past 30 days (30 days + 1 second) -> fail closed.
  const auto stale = evaluate_revocation_policy(revocation_policy_input{
      revocation_check_outcome::offline_unavailable, kNow,
      kNow - kDefaultRevocationOfflineMaxAgeSeconds - 1LL,
      kDefaultRevocationOfflineMaxAgeSeconds});
  ASSERT_FALSE(stale.has_value());
  EXPECT_EQ(stale.error().code,
            qcore::security::errors::kSecurityRevocationStale);

  // Offline with no prior check recorded -> fail closed.
  const auto never_checked = evaluate_revocation_policy(revocation_policy_input{
      revocation_check_outcome::offline_unavailable, kNow, std::nullopt,
      kDefaultRevocationOfflineMaxAgeSeconds});
  ASSERT_FALSE(never_checked.has_value());
  EXPECT_EQ(never_checked.error().code,
            qcore::security::errors::kSecurityRevocationStale);

  // Backwards clock (now < last_success) -> fail closed.
  const auto clock_skew = evaluate_revocation_policy(revocation_policy_input{
      revocation_check_outcome::offline_unavailable, kNow, kNow + 60LL,
      kDefaultRevocationOfflineMaxAgeSeconds});
  ASSERT_FALSE(clock_skew.has_value());
  EXPECT_EQ(clock_skew.error().code,
            qcore::security::errors::kSecurityRevocationStale);
}

// SEC-10: a non-positive recorded timestamp is corrupt store data
// and must fail closed — pre-fix it produced a small positive age
// and was accepted inside the grace window.
TEST(SecurityAuthenticodePolicyTest, OfflineRejectsNonPositiveLastSuccess) {
  constexpr std::int64_t kNow = 1700000000LL;
  for (const std::int64_t bad_last : {0LL, -5LL, -1700000000LL}) {
    const auto res = evaluate_revocation_policy(revocation_policy_input{
        revocation_check_outcome::offline_unavailable, kNow, bad_last,
        kDefaultRevocationOfflineMaxAgeSeconds});
    ASSERT_FALSE(res.has_value()) << "last_success=" << bad_last;
    EXPECT_EQ(res.error().code,
              qcore::security::errors::kSecurityRevocationStale);
  }
  // Clock rollback to before the epoch with a negative last_success
  // must also fail closed (age arithmetic never goes negative-accept).
  const auto res = evaluate_revocation_policy(revocation_policy_input{
      revocation_check_outcome::offline_unavailable, 100LL, -5LL,
      kDefaultRevocationOfflineMaxAgeSeconds});
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code,
            qcore::security::errors::kSecurityRevocationStale);
}

// D-45: a negative "now" is rejected as kInvalidArgument on the
// portable path too (D-39 fixed only the Win32 entry). Pre-fix the
// verified outcome accepted it and the offline outcome reported a
// revocation verdict instead of the caller defect.
TEST(SecurityAuthenticodePolicyTest, D45_NegativeNowRejectedOnPortablePath) {
  const auto verified = evaluate_revocation_policy(revocation_policy_input{
      revocation_check_outcome::verified_not_revoked, -1LL, std::nullopt,
      kDefaultRevocationOfflineMaxAgeSeconds});
  ASSERT_FALSE(verified.has_value());
  EXPECT_EQ(verified.error().code, qcore::errors::kInvalidArgument);

  const auto offline = evaluate_revocation_policy(revocation_policy_input{
      revocation_check_outcome::offline_unavailable, -1700000000LL, 100LL,
      kDefaultRevocationOfflineMaxAgeSeconds});
  ASSERT_FALSE(offline.has_value());
  EXPECT_EQ(offline.error().code, qcore::errors::kInvalidArgument);
}

namespace {

class failing_revocation_store final
    : public qcore::security::revocation_timestamp_store {
 public:
  qcore::result<std::optional<std::int64_t>>
  last_successful_revocation_check_utc() const override {
    ++read_calls;
    return qcore::result<std::optional<std::int64_t>>::err(
        qcore::make_error(qcore::errors::kIoError, "store read failed",
                          "test"));
  }
  qcore::result<void> record_successful_revocation_check_utc(
      std::int64_t /*unix_seconds*/) override {
    ++record_calls;
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kIoError, "store write failed", "test"));
  }
  mutable int read_calls = 0;
  int record_calls = 0;
};

}  // namespace

// SEC-10: revocation timestamp bookkeeping is decoupled from the
// verification verdict — a failing store neither propagates an error
// on record nor leaks its raw error on read (read failure reads as
// "no recorded check", so the policy fails closed on its own code).
TEST(SecurityAuthenticodePolicyTest, RevocationStoreFailureIsDecoupled) {
  failing_revocation_store store;
  qcore::security::detail::record_revocation_success_best_effort(
      &store, 1700000000LL);
  EXPECT_EQ(store.record_calls, 1);

  const auto last =
      qcore::security::detail::read_last_revocation_success_best_effort(
          &store);
  EXPECT_EQ(store.read_calls, 1);
  EXPECT_FALSE(last.has_value());

  // The policy then fails closed with ITS verdict, not the store's.
  const auto policy = evaluate_revocation_policy(revocation_policy_input{
      revocation_check_outcome::offline_unavailable, 1700000000LL, last,
      kDefaultRevocationOfflineMaxAgeSeconds});
  ASSERT_FALSE(policy.has_value());
  EXPECT_EQ(policy.error().code,
            qcore::security::errors::kSecurityRevocationStale);

  // Null store: both helpers are inert.
  qcore::security::detail::record_revocation_success_best_effort(nullptr,
                                                                 1700000000LL);
  EXPECT_FALSE(
      qcore::security::detail::read_last_revocation_success_best_effort(
          nullptr)
          .has_value());

  // A working store still records and reads back through the helpers.
  in_memory_revocation_store working;
  qcore::security::detail::record_revocation_success_best_effort(
      &working, 1700000000LL);
  const auto read_back =
      qcore::security::detail::read_last_revocation_success_best_effort(
          &working);
  ASSERT_TRUE(read_back.has_value());
  EXPECT_EQ(read_back.value_or(0LL), 1700000000LL);
}

#ifdef _WIN32

struct auth_temp_dir {
  std::filesystem::path path;
  explicit auth_temp_dir(const wchar_t* tag) {
    path = std::filesystem::temp_directory_path() /
           (std::wstring(L"qassimz-auth-test-") +
            std::to_wstring(::GetCurrentProcessId()) + L"-" + tag);
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
    std::filesystem::create_directories(path, ec);
  }
  ~auth_temp_dir() noexcept {
    try {
      std::error_code ec;
      std::filesystem::remove_all(path, ec);
    } catch (...) {
      std::fprintf(stderr, "auth_temp_dir: cleanup threw an exception\n");
    }
  }
  auth_temp_dir(const auth_temp_dir&) = delete;
  auth_temp_dir& operator=(const auth_temp_dir&) = delete;
  auth_temp_dir(auth_temp_dir&&) = delete;
  auth_temp_dir& operator=(auth_temp_dir&&) = delete;
};

// Finds a guaranteed embedded-Authenticode-signed Windows system binary
// (ntoskrnl.exe is always embedded-signed for early boot verification).
std::optional<std::filesystem::path> find_embedded_signed_system_binary() {
  std::array<wchar_t, MAX_PATH> sys_dir{};
  const UINT len = ::GetSystemDirectoryW(sys_dir.data(),
                                         static_cast<UINT>(sys_dir.size()));
  if (len == 0 || len >= sys_dir.size()) {
    return std::nullopt;
  }
  const std::filesystem::path root(std::wstring(sys_dir.data(), len));
  const std::array<const wchar_t*, 3> candidates = {
      L"ntoskrnl.exe",
      L"ci.dll",
      L"kernel32.dll",
  };
  for (const wchar_t* name : candidates) {
    std::filesystem::path candidate = root / name;
    if (extract_signer_sha256_thumbprint(candidate).has_value()) {
      return candidate;
    }
  }
  return std::nullopt;
}

TEST(SecurityAuthenticodeWin32Test,
     SignedSystemBinaryPinningTamperAndUnsignedRejection) {
  const std::optional<std::filesystem::path> sys_bin =
      find_embedded_signed_system_binary();
  if (!sys_bin.has_value()) {
    ADD_FAILURE() << "no embedded-signed Windows system binary found in System32";
    return;
  }
  const std::filesystem::path& sys_bin_path = *sys_bin;

  auto thumb_res = extract_signer_sha256_thumbprint(sys_bin_path);
  ASSERT_TRUE(thumb_res.has_value()) << thumb_res.error().to_string();
  const sha256_digest real_thumb = std::move(thumb_res).take_value();

  // Positive check with fresh revocation timestamp (handles both warm and cold
  // CI runner CRL caches deterministically).
  constexpr std::int64_t kNow = 1750000000LL;
  in_memory_revocation_store fresh_store(kNow - 3600LL);
  authenticode_verify_options ok_opts{};
  ok_opts.pinned_sha256_thumbprint = real_thumb;
  ok_opts.revocation_store = &fresh_store;
  ok_opts.now_utc_seconds = kNow;

  const auto verified = verify_authenticode_file(sys_bin_path, ok_opts);
  ASSERT_TRUE(verified.has_value()) << verified.error().to_string();

  // Wrong pinned thumbprint -> kSecurityThumbprintMismatch.
  authenticode_verify_options wrong_pin_opts = ok_opts;
  wrong_pin_opts.pinned_sha256_thumbprint[0] = static_cast<std::uint8_t>(
      wrong_pin_opts.pinned_sha256_thumbprint[0] ^ 0xFFU);
  const auto wrong_pin =
      verify_authenticode_file(sys_bin_path, wrong_pin_opts);
  ASSERT_FALSE(wrong_pin.has_value());
  EXPECT_EQ(wrong_pin.error().code,
            qcore::security::errors::kSecurityThumbprintMismatch);

  // Tampered copy of the signed binary -> kSecurityAuthenticodeInvalid.
  auth_temp_dir scratch(L"tamper");
  const std::filesystem::path tampered_copy = scratch.path / L"tampered.exe";
  std::error_code copy_ec;
  ASSERT_TRUE(
      std::filesystem::copy_file(sys_bin_path, tampered_copy, copy_ec))
      << copy_ec.message();
  {
    std::fstream mut(tampered_copy,
                     std::ios::binary | std::ios::in | std::ios::out);
    ASSERT_TRUE(mut.good());
    mut.seekg(0, std::ios::end);
    const std::streamoff total = mut.tellg();
    ASSERT_GT(total, 1024);
    const std::streamoff flip_pos = total / 2;
    mut.seekg(flip_pos);
    char byte = 0;
    ASSERT_TRUE(mut.read(&byte, 1).good());
    byte = static_cast<char>(static_cast<unsigned char>(byte) ^ 0xFFU);
    mut.seekp(flip_pos);
    ASSERT_TRUE(mut.write(&byte, 1).good());
  }
  const auto tampered_res = verify_authenticode_file(tampered_copy, ok_opts);
  ASSERT_FALSE(tampered_res.has_value());
  EXPECT_EQ(tampered_res.error().code,
            qcore::security::errors::kSecurityAuthenticodeInvalid);

  // Unsigned plain file -> kSecurityAuthenticodeInvalid.
  const std::filesystem::path unsigned_file = scratch.path / L"unsigned.bin";
  {
    std::ofstream out(unsigned_file, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.good());
    out << "unsigned-binary-content";
  }
  const auto unsigned_res = verify_authenticode_file(unsigned_file, ok_opts);
  ASSERT_FALSE(unsigned_res.has_value());
  EXPECT_EQ(unsigned_res.error().code,
            qcore::security::errors::kSecurityAuthenticodeInvalid);
}

// SEC-10: revocation timestamp bookkeeping must not invalidate a
// successful verification. A store whose record() always fails still
// yields a successful verify of the signed system binary (pre-fix,
// the primary-success path returned the store's error).
TEST(SecurityAuthenticodeWin32Test,
     RevocationStoreFailureDoesNotInvalidateVerification) {
  const std::optional<std::filesystem::path> sys_bin =
      find_embedded_signed_system_binary();
  if (!sys_bin.has_value()) {
    ADD_FAILURE() << "no embedded-signed Windows system binary found in System32";
    return;
  }
  auto thumb_res = extract_signer_sha256_thumbprint(*sys_bin);
  ASSERT_TRUE(thumb_res.has_value()) << thumb_res.error().to_string();

  // Record fails, read returns a fresh timestamp: whichever path
  // WinVerifyTrust takes (online success or offline grace), the
  // verdict must be success.
  class record_failing_store final
      : public qcore::security::revocation_timestamp_store {
   public:
    explicit record_failing_store(std::int64_t last_ok) : last_ok_(last_ok) {}
    qcore::result<std::optional<std::int64_t>>
    last_successful_revocation_check_utc() const override {
      return qcore::result<std::optional<std::int64_t>>::ok(last_ok_);
    }
    qcore::result<void> record_successful_revocation_check_utc(
        std::int64_t /*unix_seconds*/) override {
      return qcore::result<void>::err(qcore::make_error(
          qcore::errors::kIoError, "simulated store write failure", "test"));
    }

   private:
    std::int64_t last_ok_;
  };

  constexpr std::int64_t kNow = 1750000000LL;
  record_failing_store store(kNow - 3600LL);
  authenticode_verify_options opts{};
  opts.pinned_sha256_thumbprint = std::move(thumb_res).take_value();
  opts.revocation_store = &store;
  opts.now_utc_seconds = kNow;
  const auto verified = verify_authenticode_file(*sys_bin, opts);
  EXPECT_TRUE(verified.has_value()) << verified.error().to_string();
}

namespace {

// SEC-10 seam fixtures: fabricated CRYPT_PROVIDER_DATA so the
// nested-signature policy is testable without a dual-signed binary.
// WTHelperGetProvSignerFromChain / WTHelperGetProvCertFromChain are
// plain array indexing over these structs.
struct fake_cert {
  CERT_CONTEXT context{};
  std::vector<std::uint8_t> der;
  explicit fake_cert(std::vector<std::uint8_t> der_bytes)
      : der(std::move(der_bytes)) {
    context.dwCertEncodingType = X509_ASN_ENCODING;
    context.pbCertEncoded = der.data();
    context.cbCertEncoded = static_cast<DWORD>(der.size());
  }
};

struct fake_signer {
  std::vector<fake_cert> certs;
  std::vector<CRYPT_PROVIDER_CERT> prov_certs;
  std::vector<CRYPT_PROVIDER_SGNR> countersigners;
  CRYPT_PROVIDER_SGNR signer{};

  void build(HRESULT dw_error) {
    prov_certs.resize(certs.size());
    for (std::size_t i = 0; i < certs.size(); ++i) {
      prov_certs[i] = {};
      prov_certs[i].cbStruct = sizeof(CRYPT_PROVIDER_CERT);
      prov_certs[i].pCert = &certs[i].context;
      prov_certs[i].dwError = 0;
    }
    signer = {};
    signer.cbStruct = sizeof(CRYPT_PROVIDER_SGNR);
    signer.csCertChain = static_cast<DWORD>(prov_certs.size());
    signer.pasCertChain = prov_certs.data();
    signer.dwError = static_cast<DWORD>(dw_error);
    signer.csCounterSigners =
        static_cast<DWORD>(countersigners.size());
    signer.pasCounterSigners =
        countersigners.empty() ? nullptr : countersigners.data();
  }
};

struct fake_provider {
  std::vector<fake_signer> signers;
  CRYPT_PROVIDER_DATA prov{};

  void build() {
    prov = {};
    prov.cbStruct = sizeof(CRYPT_PROVIDER_DATA);
    prov.csSigners = static_cast<DWORD>(signers.size());
    // pasSigners must point at a contiguous CRYPT_PROVIDER_SGNR array;
    // fake_signer owns one each, so rebuild a contiguous view.
    signer_array.clear();
    for (fake_signer& s : signers) {
      signer_array.push_back(s.signer);
    }
    prov.pasSigners = signer_array.data();
  }
  std::vector<CRYPT_PROVIDER_SGNR> signer_array;
};

sha256_digest thumb_of(const std::vector<std::uint8_t>& der) {
  auto digest = qcore::security::sha256(der);
  EXPECT_TRUE(digest.has_value());
  return digest.value();
}

}  // namespace

TEST(SecurityAuthenticodeWin32Test, D39_NegativeNowRejectedZeroIsSentinel) {
  // D-39: a negative now_utc_seconds override is rejected with
  // kInvalidArgument instead of silently substituting the system
  // clock; 0 remains the system-clock sentinel and proceeds past
  // validation (proven by reaching the pin check).
  const std::optional<std::filesystem::path> sys_bin =
      find_embedded_signed_system_binary();
  if (!sys_bin.has_value()) {
    ADD_FAILURE() << "no embedded-signed Windows system binary found in System32";
    return;
  }
  auto thumb_res = extract_signer_sha256_thumbprint(*sys_bin);
  ASSERT_TRUE(thumb_res.has_value()) << thumb_res.error().to_string();
  const sha256_digest real_thumb = std::move(thumb_res).take_value();

  authenticode_verify_options negative_opts{};
  negative_opts.pinned_sha256_thumbprint = real_thumb;
  negative_opts.now_utc_seconds = -1;
  const auto negative = verify_authenticode_file(*sys_bin, negative_opts);
  ASSERT_FALSE(negative.has_value());
  EXPECT_EQ(negative.error().code, qcore::errors::kInvalidArgument);

  authenticode_verify_options zero_opts = negative_opts;
  zero_opts.now_utc_seconds = 0;
  zero_opts.pinned_sha256_thumbprint[0] = static_cast<std::uint8_t>(
      zero_opts.pinned_sha256_thumbprint[0] ^ 0xFFU);
  const auto zero = verify_authenticode_file(*sys_bin, zero_opts);
  ASSERT_FALSE(zero.has_value());
  EXPECT_EQ(zero.error().code,
            qcore::security::errors::kSecurityThumbprintMismatch);
}

TEST(SecurityAuthenticodeWin32Test, NestedSignersAllMustMatchPin) {
  const std::vector<std::uint8_t> der_a = {0x30, 0x03, 0x02, 0x01, 0x05};
  const std::vector<std::uint8_t> der_b = {0x30, 0x03, 0x02, 0x01, 0x07};
  const sha256_digest pin = thumb_of(der_a);

  // Two signers, both pinned -> accepted.
  {
    fake_provider provider;
    provider.signers.resize(2);
    provider.signers[0].certs.emplace_back(der_a);
    provider.signers[0].build(0);
    provider.signers[1].certs.emplace_back(der_a);
    provider.signers[1].build(0);
    provider.build();
    const auto res = qcore::security::detail::verify_signers_against_pin(
        &provider.prov, pin);
    EXPECT_TRUE(res.has_value()) << res.error().to_string();
  }

  // Second signer not pinned -> mismatch (pre-fix only signer 0 was
  // checked, so this passed: the nested-signature hole).
  {
    fake_provider provider;
    provider.signers.resize(2);
    provider.signers[0].certs.emplace_back(der_a);
    provider.signers[0].build(0);
    provider.signers[1].certs.emplace_back(der_b);
    provider.signers[1].build(0);
    provider.build();
    const auto res = qcore::security::detail::verify_signers_against_pin(
        &provider.prov, pin);
    ASSERT_FALSE(res.has_value());
    EXPECT_EQ(res.error().code,
              qcore::security::errors::kSecurityThumbprintMismatch);
  }

  // Signer chain error -> invalid, even with a matching leaf.
  {
    fake_provider provider;
    provider.signers.resize(1);
    provider.signers[0].certs.emplace_back(der_a);
    provider.signers[0].build(CERT_E_UNTRUSTEDROOT);
    provider.build();
    const auto res = qcore::security::detail::verify_signers_against_pin(
        &provider.prov, pin);
    ASSERT_FALSE(res.has_value());
    EXPECT_EQ(res.error().code,
              qcore::security::errors::kSecurityAuthenticodeInvalid);
  }

  // Zero signers -> invalid.
  {
    fake_provider provider;
    provider.build();
    const auto res = qcore::security::detail::verify_signers_against_pin(
        &provider.prov, pin);
    ASSERT_FALSE(res.has_value());
    EXPECT_EQ(res.error().code,
              qcore::security::errors::kSecurityAuthenticodeInvalid);
  }
}

TEST(SecurityAuthenticodeWin32Test, D41_DualSignedRejectionNamesSingleSignerPin) {
  // D-41 (chosen option: keep the SEC-10 all-signers rule, document
  // the single-signer constraint, and name it in the error): a
  // dual-signed binary whose second signer carries a different leaf
  // is rejected, and the error says why.
  const std::vector<std::uint8_t> der_a = {0x30, 0x03, 0x02, 0x01, 0x05};
  const std::vector<std::uint8_t> der_b = {0x30, 0x03, 0x02, 0x01, 0x07};
  const sha256_digest pin = thumb_of(der_a);

  fake_provider provider;
  provider.signers.resize(2);
  provider.signers[0].certs.emplace_back(der_a);
  provider.signers[0].build(0);
  provider.signers[1].certs.emplace_back(der_b);
  provider.signers[1].build(0);
  provider.build();
  const auto res = qcore::security::detail::verify_signers_against_pin(
      &provider.prov, pin);
  ASSERT_FALSE(res.has_value());
  EXPECT_EQ(res.error().code,
            qcore::security::errors::kSecurityThumbprintMismatch);
  EXPECT_NE(res.error().message.find("single-signer pin"),
            std::string::npos);
}

TEST(SecurityAuthenticodeWin32Test, CountersignerMustBeErrorFreeNotPinned) {
  const std::vector<std::uint8_t> der_a = {0x30, 0x03, 0x02, 0x01, 0x05};
  const std::vector<std::uint8_t> der_tsa = {0x30, 0x03, 0x02, 0x01, 0x09};
  const sha256_digest pin = thumb_of(der_a);

  fake_cert tsa_cert(der_tsa);
  CRYPT_PROVIDER_CERT tsa_prov_cert{};
  tsa_prov_cert.cbStruct = sizeof(CRYPT_PROVIDER_CERT);
  tsa_prov_cert.pCert = &tsa_cert.context;
  tsa_prov_cert.dwError = 0;

  auto make_provider = [&](HRESULT countersigner_error) {
    fake_provider provider;
    provider.signers.resize(1);
    provider.signers[0].certs.emplace_back(der_a);
    CRYPT_PROVIDER_SGNR counter{};
    counter.cbStruct = sizeof(CRYPT_PROVIDER_SGNR);
    counter.csCertChain = 1;
    counter.pasCertChain = &tsa_prov_cert;
    counter.dwError = static_cast<DWORD>(countersigner_error);
    provider.signers[0].countersigners.push_back(counter);
    provider.signers[0].build(0);
    provider.build();
    return provider;
  };

  // Timestamp countersigner with a different (TSA) leaf, error-free:
  // accepted — countersigners are not pin-matched.
  {
    fake_provider provider = make_provider(0);
    const auto res = qcore::security::detail::verify_signers_against_pin(
        &provider.prov, pin);
    EXPECT_TRUE(res.has_value()) << res.error().to_string();
  }

  // Countersigner chain error -> invalid.
  {
    fake_provider provider = make_provider(CERT_E_EXPIRED);
    const auto res = qcore::security::detail::verify_signers_against_pin(
        &provider.prov, pin);
    ASSERT_FALSE(res.has_value());
    EXPECT_EQ(res.error().code,
              qcore::security::errors::kSecurityAuthenticodeInvalid);
  }
}

#endif  // _WIN32

}  // namespace
