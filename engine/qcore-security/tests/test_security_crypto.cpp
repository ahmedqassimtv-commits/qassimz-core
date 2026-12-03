// qcore::security crypto & secret_buffer tests (Phase 05 PR 2).
// Runs on both Linux (portable FIPS 180-4 SHA-256 + volatile secure_zero) and
// Windows (CNG BCrypt SHA-256 + SecureZeroMemory).
#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "qcore/security/crypto.hpp"
#include "qcore/security/secret_buffer.hpp"

namespace {

using qcore::security::constant_time_equal;
using qcore::security::secret_buffer;
using qcore::security::secure_zero;
using qcore::security::sha256;
using qcore::security::sha256_digest;

static_assert(!std::is_copy_constructible_v<secret_buffer>,
              "secret_buffer must not be copy-constructible");
static_assert(!std::is_copy_assignable_v<secret_buffer>,
              "secret_buffer must not be copy-assignable");
static_assert(std::is_move_constructible_v<secret_buffer>,
              "secret_buffer must be move-constructible");
static_assert(std::is_move_assignable_v<secret_buffer>,
              "secret_buffer must be move-assignable");
static_assert(!std::is_convertible_v<secret_buffer, std::string_view>,
              "secret_buffer must not implicitly convert to string_view");
static_assert(!std::is_convertible_v<secret_buffer, std::string>,
              "secret_buffer must not implicitly convert to std::string");
static_assert(
    !std::is_convertible_v<secret_buffer, std::span<const std::uint8_t>>,
    "secret_buffer must not implicitly convert to byte span");

std::string hex_encode(const sha256_digest& digest) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string out;
  out.reserve(digest.size() * 2U);
  for (const std::uint8_t byte : digest) {
    out.push_back(kHex[(byte >> 4U) & 0x0FU]);
    out.push_back(kHex[byte & 0x0FU]);
  }
  return out;
}

TEST(SecuritySecretBufferTest, SecureZeroWipesBackingMemory) {
  std::vector<std::uint8_t> backing(64U, 0xA5U);
  secure_zero(backing.data(), backing.size());
  for (const std::uint8_t byte : backing) {
    EXPECT_EQ(byte, 0U);
  }
  // Safe on null and zero-length inputs.
  secure_zero(nullptr, 0U);
  secure_zero(backing.data(), 0U);
}

TEST(SecuritySecretBufferTest, FromBytesMoveAndResetSemantics) {
  const std::array<std::uint8_t, 5> raw{0x10, 0x20, 0x30, 0x40, 0x50};
  auto created = secret_buffer::from_bytes(raw);
  ASSERT_TRUE(created.has_value());
  secret_buffer buf = std::move(created).take_value();
  ASSERT_FALSE(buf.empty());
  ASSERT_EQ(buf.size(), raw.size());
  EXPECT_TRUE(constant_time_equal(buf.bytes(), raw));

  secret_buffer moved_ctor(std::move(buf));
  EXPECT_FALSE(moved_ctor.empty());
  EXPECT_EQ(moved_ctor.size(), raw.size());
  EXPECT_TRUE(constant_time_equal(moved_ctor.bytes(), raw));

  const std::array<std::uint8_t, 3> other_raw{0xAA, 0xBB, 0xCC};
  auto other_res = secret_buffer::from_bytes(other_raw);
  ASSERT_TRUE(other_res.has_value());
  secret_buffer target = std::move(other_res).take_value();
  target = std::move(moved_ctor);
  EXPECT_FALSE(target.empty());
  EXPECT_EQ(target.size(), raw.size());
  EXPECT_TRUE(constant_time_equal(target.bytes(), raw));

  target.reset();
  EXPECT_TRUE(target.empty());
  EXPECT_EQ(target.size(), 0U);
  EXPECT_TRUE(target.bytes().empty());
}

TEST(SecuritySecretBufferTest, EmptyInputProducesEmptyBuffer) {
  auto created = secret_buffer::from_bytes({});
  ASSERT_TRUE(created.has_value());
  const secret_buffer buf = std::move(created).take_value();
  EXPECT_TRUE(buf.empty());
  EXPECT_EQ(buf.size(), 0U);
}

TEST(SecuritySha256Test, KnownAnswerVectors) {
  // Empty string
  const auto empty_hash = sha256({});
  ASSERT_TRUE(empty_hash.has_value()) << empty_hash.error().to_string();
  EXPECT_EQ(hex_encode(empty_hash.value()),
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

  // "abc"
  const std::array<std::uint8_t, 3> abc{'a', 'b', 'c'};
  const auto abc_hash = sha256(abc);
  ASSERT_TRUE(abc_hash.has_value()) << abc_hash.error().to_string();
  EXPECT_EQ(hex_encode(abc_hash.value()),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

  // 56-byte NIST multi-block vector (forces padding across two blocks)
  const std::string_view multi =
      "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
  std::vector<std::uint8_t> multi_bytes(multi.begin(), multi.end());
  const auto multi_hash = sha256(multi_bytes);
  ASSERT_TRUE(multi_hash.has_value()) << multi_hash.error().to_string();
  EXPECT_EQ(hex_encode(multi_hash.value()),
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

TEST(SecuritySha256Test, OneMiBPatternIsDeterministicAndSensitive) {
  // 1,000,000 'a' bytes (NIST long vector)
  const std::vector<std::uint8_t> million_a(1000000U, static_cast<std::uint8_t>('a'));
  const auto digest = sha256(million_a);
  ASSERT_TRUE(digest.has_value()) << digest.error().to_string();
  EXPECT_EQ(hex_encode(digest.value()),
            "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

  std::vector<std::uint8_t> flipped = million_a;
  flipped[500000U] = static_cast<std::uint8_t>('b');
  const auto flipped_digest = sha256(flipped);
  ASSERT_TRUE(flipped_digest.has_value());
  EXPECT_FALSE(constant_time_equal(digest.value(), flipped_digest.value()));
}

}  // namespace
