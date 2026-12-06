// F-19: the worker's session-token parse wipes the token text
// and decoded bytes on every failure path, including the
// wrong-length path that previously returned without wiping.
#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "qcore/ipc/auth.hpp"
#include "token_load.hpp"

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

// The analyzer proves literal inputs constant, which turns the
// wipe assertions below into constant comparisons (C6326) — it
// propagates through noinline helpers, so the inputs arrive
// through mutable globals the test body sets, and every result
// is read through a volatile local the analyzer cannot fold.
// The assertions stay about the parse's behaviour.
std::string g_token_text_input;
std::vector<std::uint8_t> g_token_bytes_input;

bool VolatileRead(bool value) {
  volatile bool read = value;
  return read;
}

}  // namespace

TEST(WorkerTokenLoad, F19_WrongLengthTokenWipesBuffers) {
  g_token_text_input = "abcd";  // valid hex, wrong length
  g_token_bytes_input = {};
  std::string token_text = g_token_text_input;
  std::vector<std::uint8_t> token_bytes = g_token_bytes_input;
  qcore::ipc::session_token token{};
  const auto parsed =
      qcore::worker::parse_session_token(token_text, token_bytes, token);
  volatile bool parsed_ok = parsed.has_value();
  EXPECT_FALSE(parsed_ok);
  EXPECT_TRUE(VolatileRead(AllZero(token_text)))
      << "wrong-length path must wipe the token text";
  EXPECT_TRUE(VolatileRead(AllZero(token_bytes)))
      << "wrong-length path must wipe the decoded bytes";
}

TEST(WorkerTokenLoad, F19_InvalidHexWipesBuffers) {
  g_token_text_input = "zz";
  g_token_bytes_input = {0x11U, 0x22U};
  std::string token_text = g_token_text_input;
  std::vector<std::uint8_t> token_bytes = g_token_bytes_input;
  qcore::ipc::session_token token{};
  const auto parsed =
      qcore::worker::parse_session_token(token_text, token_bytes, token);
  volatile bool parsed_ok = parsed.has_value();
  EXPECT_FALSE(parsed_ok);
  EXPECT_TRUE(VolatileRead(AllZero(token_text)));
  EXPECT_TRUE(VolatileRead(AllZero(token_bytes)));
}

TEST(WorkerTokenLoad, F19_ValidTokenParsesAndWipesBuffers) {
  g_token_text_input =
      "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
  g_token_bytes_input = {};
  std::string token_text = g_token_text_input;
  std::vector<std::uint8_t> token_bytes = g_token_bytes_input;
  qcore::ipc::session_token token{};
  const auto parsed =
      qcore::worker::parse_session_token(token_text, token_bytes, token);
  volatile bool parsed_ok = parsed.has_value();
  ASSERT_TRUE(parsed_ok) << parsed.error().to_string();
  volatile std::uint8_t first_byte = token[0];
  EXPECT_EQ(first_byte, 0xAAU);
  EXPECT_TRUE(VolatileRead(AllZero(token_text)));
  EXPECT_TRUE(VolatileRead(AllZero(token_bytes)));
}
