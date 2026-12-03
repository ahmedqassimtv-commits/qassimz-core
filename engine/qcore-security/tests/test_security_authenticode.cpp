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

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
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

#endif  // _WIN32

}  // namespace
