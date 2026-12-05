// test_credential_manager_standard_user — proves the Credential
// Manager path (write, read back, delete, and the missing-target
// failure) under a standard-user account; it requires a
// standard-user session and is not run by the hosted CI (GitHub
// Windows runners are administrators), so it is built only under
// QASSIMZ_STANDARD_USER_TESTS=ON on a standard-user machine
// (Phase 06 Step 4, item 4.1 — declared gap on hosted CI).
#include <gtest/gtest.h>

#include <array>
#include <cstdint>
#include <string>

#include "qcore/error.hpp"
#include "qcore/security/credential_store.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/secret_buffer.hpp"

namespace {

using qcore::security::credential_erase;
using qcore::security::credential_load;
using qcore::security::credential_store;
using qcore::security::secret_buffer;

struct cred_cleanup_guard {
  std::string purpose;
  ~cred_cleanup_guard() { (void)credential_erase(purpose); }
};

}  // namespace

TEST(CredentialManagerStandardUserTest, WriteReadDeleteAndFailurePath) {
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
