// test_credential_manager_standard_user — proves the Credential
// Manager path (write, read back, delete, and the missing-target
// failure) under a standard-user account; it requires a
// standard-user session and is not run by the hosted CI (GitHub
// Windows runners are administrators) — CI compiles it, and the
// test itself fails loudly when elevated; it runs under
// QASSIMZ_STANDARD_USER_TESTS=ON on a standard-user machine
// (Phase 06 Step 4, item 4.1 — declared gap on hosted CI).
#include <gtest/gtest.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <array>
#include <cstdint>
#include <string>
#include <utility>

#include "qcore/error.hpp"
#include "qcore/security/credential_store.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/secret_buffer.hpp"

namespace {

using qcore::security::credential_erase;
using qcore::security::credential_load;
using qcore::security::credential_store;
using qcore::security::secret_buffer;

// A standard-user test that passes as administrator proves
// nothing: fail loudly when the process token is elevated.
bool process_is_elevated() {
  HANDLE token = nullptr;
  if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token) ==
      FALSE) {
    return true;  // cannot prove standard user: treat as elevated
  }
  TOKEN_ELEVATION elevation{};
  DWORD returned = 0;
  const BOOL queried = ::GetTokenInformation(
      token, TokenElevation, &elevation, sizeof(elevation), &returned);
  ::CloseHandle(token);
  return queried == FALSE || elevation.TokenIsElevated != 0;
}

struct cred_cleanup_guard {
  std::string purpose;
  explicit cred_cleanup_guard(std::string purpose_value)
      : purpose(std::move(purpose_value)) {}
  ~cred_cleanup_guard() { (void)credential_erase(purpose); }
  cred_cleanup_guard(const cred_cleanup_guard&) = delete;
  cred_cleanup_guard& operator=(const cred_cleanup_guard&) = delete;
  cred_cleanup_guard(cred_cleanup_guard&&) = delete;
  cred_cleanup_guard& operator=(cred_cleanup_guard&&) = delete;
};

}  // namespace

TEST(CredentialManagerStandardUserTest, WriteReadDeleteAndFailurePath) {
  ASSERT_FALSE(process_is_elevated())
      << "standard-user test requires a non-elevated token; run it "
         "from a standard-user session (QASSIMZ_STANDARD_USER_TESTS)";
  const std::string purpose =
      "test-stduser-cred-" +
      std::to_string(static_cast<unsigned long>(::GetCurrentProcessId()));
  cred_cleanup_guard cleanup{purpose};
  (void)credential_erase(purpose);

  // Failure path first: a missing target reports kNotFound, never a
  // fabricated empty secret.
  const auto missing = credential_load(purpose);
  ASSERT_FALSE(missing.has_value());
  EXPECT_EQ(missing.error().code, qcore::errors::kNotFound);

  const std::array<std::uint8_t, 12> secret_raw{
      's', 't', 'd', '-', 'u', 's', 'e', 'r', '-', 'k', 'e', 'y'};
  auto made = secret_buffer::from_bytes(secret_raw);
  ASSERT_TRUE(made.has_value());
  const secret_buffer secret = std::move(made).take_value();

  const auto stored = credential_store(purpose, secret);
  ASSERT_TRUE(stored.has_value()) << stored.error().to_string();

  auto loaded = credential_load(purpose);
  ASSERT_TRUE(loaded.has_value()) << loaded.error().to_string();
  const secret_buffer got = std::move(loaded).take_value();
  EXPECT_EQ(got.size(), secret_raw.size());

  const auto erased = credential_erase(purpose);
  ASSERT_TRUE(erased.has_value()) << erased.error().to_string();
  const auto gone = credential_load(purpose);
  ASSERT_FALSE(gone.has_value());
  EXPECT_EQ(gone.error().code, qcore::errors::kNotFound);
}
