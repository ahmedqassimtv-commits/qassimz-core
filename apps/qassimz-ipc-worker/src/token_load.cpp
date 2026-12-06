#include "token_load.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/ipc/auth.hpp"
#include "qcore/result.hpp"
#include "qcore/security/secret_buffer.hpp"

namespace qcore::worker {

qcore::result<std::vector<std::uint8_t>> decode_token_hex(
    std::string_view text) {
  const auto hex_value = [](char c) -> int {
    if (c >= '0' && c <= '9') {
      return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
      return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
      return c - 'A' + 10;
    }
    return -1;
  };
  if (text.size() % 2U != 0U) {
    return qcore::result<std::vector<std::uint8_t>>::err(
        qcore::make_error(qcore::errors::kInvalidArgument,
                          "odd hex length", "qcore.worker"));
  }
  std::vector<std::uint8_t> bytes;
  bytes.reserve(text.size() / 2U);
  for (std::size_t i = 0; i < text.size(); i += 2U) {
    const int hi = hex_value(text[i]);
    const int lo = hex_value(text[i + 1U]);
    if (hi < 0 || lo < 0) {
      qcore::security::secure_zero(bytes.data(), bytes.size());
      return qcore::result<std::vector<std::uint8_t>>::err(
          qcore::make_error(qcore::errors::kInvalidArgument,
                            "non-hex character in token",
                            "qcore.worker"));
    }
    bytes.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
  }
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(bytes));
}

qcore::result<void> parse_session_token(
    std::string& token_text, std::vector<std::uint8_t>& token_bytes,
    qcore::ipc::session_token& out) {
  const auto wipe = [&]() {
    qcore::security::secure_zero(token_text.data(), token_text.size());
    qcore::security::secure_zero(token_bytes.data(), token_bytes.size());
  };
  auto decoded = decode_token_hex(token_text);
  if (!decoded.has_value()) {
    wipe();
    return qcore::result<void>::err(decoded.error());
  }
  // Wipe the caller's previous buffer before it is replaced:
  // move-assignment would release those bytes unzeroed.
  qcore::security::secure_zero(token_bytes.data(), token_bytes.size());
  token_bytes = std::move(decoded).take_value();
  if (token_bytes.size() != qcore::ipc::kSessionTokenBytes) {
    wipe();
    return qcore::result<void>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "session token has the wrong length", "qcore.worker"));
  }
  std::copy(token_bytes.begin(), token_bytes.end(), out.begin());
  wipe();
  return qcore::result<void>::ok();
}

}  // namespace qcore::worker
