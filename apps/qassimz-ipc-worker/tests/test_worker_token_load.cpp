// F-19: worker session token parsing wipes the caller's hex buffer on
// every exit path (valid, wrong length, invalid hex).
#include <gtest/gtest.h>

#include <cstdint>
#include <string>

#include "qcore/error.hpp"
#include "qcore/ipc/auth.hpp"
#include "token_load.hpp"

namespace {

TEST(WorkerTokenLoad, ValidHexDecodesAndWipesInputBuffer) {
  std::string raw =
      "000102030405060708090a0b0c0d0e0f"
      "101112131415161718191a1b1c1d1e1f";
  auto parsed = qassimz::worker::parse_session_token_hex(raw);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().to_string();
  EXPECT_TRUE(qassimz::worker::is_buffer_all_zero(raw.data(), raw.size()));

  const qcore::ipc::session_token& token = parsed.value();
  for (std::size_t i = 0; i < token.size(); ++i) {
    EXPECT_EQ(token[i], static_cast<std::uint8_t>(i));
  }
}

TEST(WorkerTokenLoad, WrongLengthFailsAndWipesInputBuffer) {
  std::string raw = "0123456789abcdef0123456789abcdef";
  auto parsed = qassimz::worker::parse_session_token_hex(raw);
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code, qcore::errors::kInvalidArgument);
  EXPECT_TRUE(qassimz::worker::is_buffer_all_zero(raw.data(), raw.size()));
}

TEST(WorkerTokenLoad, InvalidHexFailsAndWipesInputBuffer) {
  std::string raw =
      "000102030405060708090a0b0c0d0e0f"
      "101112131415161718191a1b1c1d1ezz";
  auto parsed = qassimz::worker::parse_session_token_hex(raw);
  ASSERT_FALSE(parsed.has_value());
  EXPECT_EQ(parsed.error().code, qcore::errors::kInvalidArgument);
  EXPECT_TRUE(qassimz::worker::is_buffer_all_zero(raw.data(), raw.size()));
}

}  // namespace
