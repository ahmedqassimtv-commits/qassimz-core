// F-19: the worker's session-token parse wipes the token text
// and decoded bytes on every failure path, including the
// wrong-length path that previously returned without wiping.
#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "qcore/ipc/auth.hpp"
#include "token_load.hpp"
#include "token_load_test_inputs.hpp"

namespace {

bool AllZero(const std::string& text) {
  for (const char c : text) {
    if (c != '\0') {
      return false;
    }
  }
  return true;
}

bool AllZero(const std::vector<std::uint8_t>& bytes) {
  for (const std::uint8_t b : bytes) {
    if (b != 0U) {
      return false;
    }
  }
  return true;
}

// The inputs come from token_load_test_inputs.cpp (a separate
// TU) so /analyze cannot prove them constant and fold the wipe
// assertions into constant comparisons (C6326).

}  // namespace

TEST(WorkerTokenLoad, F19_WrongLengthTokenWipesBuffers) {
  std::string token_text = OpaqueTokenText("abcd");  // valid hex, wrong length
  std::vector<std::uint8_t> token_bytes = OpaqueTokenBytes({});
  qcore::ipc::session_token token{};
  const auto parsed =
      qcore::worker::parse_session_token(token_text, token_bytes, token);
  EXPECT_FALSE(parsed.has_value());
  EXPECT_TRUE(AllZero(token_text))
      << "wrong-length path must wipe the token text";
  EXPECT_TRUE(AllZero(token_bytes))
      << "wrong-length path must wipe the decoded bytes";
}

TEST(WorkerTokenLoad, F19_InvalidHexWipesBuffers) {
  std::string token_text = OpaqueTokenText("zz");
  std::vector<std::uint8_t> token_bytes = OpaqueTokenBytes({0x11U, 0x22U});
  qcore::ipc::session_token token{};
  const auto parsed =
      qcore::worker::parse_session_token(token_text, token_bytes, token);
  EXPECT_FALSE(parsed.has_value());
  EXPECT_TRUE(AllZero(token_text));
  EXPECT_TRUE(AllZero(token_bytes));
}

TEST(WorkerTokenLoad, F19_ValidTokenParsesAndWipesBuffers) {
  std::string token_text = OpaqueTokenText(
      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
  std::vector<std::uint8_t> token_bytes = OpaqueTokenBytes({});
  qcore::ipc::session_token token{};
  const auto parsed =
      qcore::worker::parse_session_token(token_text, token_bytes, token);
  ASSERT_TRUE(parsed.has_value()) << parsed.error().to_string();
  EXPECT_EQ(token[0], 0xAAU);
  EXPECT_TRUE(AllZero(token_text));
  EXPECT_TRUE(AllZero(token_bytes));
}
