// apps/qassimz-ipc-worker — session token hex parsing (F-19).
#include "token_load.hpp"

#include <cstddef>
#include <cstdint>
#include <string>

#include "qcore/error.hpp"
#include "qcore/security/secret_buffer.hpp"

namespace qassimz::worker {
namespace {

constexpr const char* kCategory = "qcore.ipc.worker";

class buffer_wiper {
 public:
  buffer_wiper(void* data, std::size_t size) noexcept
      : data_(data), size_(size) {}
  ~buffer_wiper() noexcept {
    if (data_ != nullptr && size_ > 0) {
      qcore::security::secure_zero(data_, size_);
    }
  }
  buffer_wiper(const buffer_wiper&) = delete;
  buffer_wiper& operator=(const buffer_wiper&) = delete;
  buffer_wiper(buffer_wiper&&) = delete;
  buffer_wiper& operator=(buffer_wiper&&) = delete;

 private:
  void* data_;
  std::size_t size_;
};

int hex_nibble(char ch) noexcept {
  if (ch >= '0' && ch <= '9') {
    return ch - '0';
  }
  if (ch >= 'a' && ch <= 'f') {
    return 10 + (ch - 'a');
  }
  if (ch >= 'A' && ch <= 'F') {
    return 10 + (ch - 'A');
  }
  return -1;
}

}  // namespace

qcore::result<qcore::ipc::session_token> parse_session_token_hex(
    std::string& token_text) {
  // Wipe the caller's hex buffer unconditionally on every exit path.
  const buffer_wiper input_wiper(token_text.data(), token_text.size());

  constexpr std::size_t kExpectedHexChars =
      2U * qcore::ipc::kSessionTokenBytes;
  if (token_text.size() != kExpectedHexChars) {
    return qcore::result<qcore::ipc::session_token>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "session token must be " + std::to_string(kExpectedHexChars) +
            " hex chars",
        kCategory));
  }

  qcore::ipc::session_token decoded{};
  for (std::size_t i = 0; i < qcore::ipc::kSessionTokenBytes; ++i) {
    const int hi = hex_nibble(token_text[2U * i]);
    const int lo = hex_nibble(token_text[(2U * i) + 1U]);
    if (hi < 0 || lo < 0) {
      qcore::security::secure_zero(decoded.data(), decoded.size());
      return qcore::result<qcore::ipc::session_token>::err(qcore::make_error(
          qcore::errors::kInvalidArgument, "session token is not valid hex",
          kCategory));
    }
    decoded[i] = static_cast<std::uint8_t>(
        (static_cast<unsigned int>(hi) << 4U) |
        static_cast<unsigned int>(lo));
  }

  return qcore::result<qcore::ipc::session_token>::ok(decoded);
}

bool is_buffer_all_zero(const void* data, std::size_t size) noexcept {
  if (size == 0) {
    return true;
  }
  if (data == nullptr) {
    return false;
  }
  const auto* bytes = static_cast<const unsigned char*>(data);
  unsigned char acc = 0;
  for (std::size_t i = 0; i < size; ++i) {
    acc = static_cast<unsigned char>(acc | bytes[i]);
  }
  return acc == 0;
}

}  // namespace qassimz::worker
