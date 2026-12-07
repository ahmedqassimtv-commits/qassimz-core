// Portable credential target-name validation (Phase 05 PR 2).
#include "qcore/security/credential_store.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "qcore/error.hpp"

namespace qcore::security {

qcore::result<std::string> build_credential_target_name(
    std::string_view purpose) {
  constexpr std::size_t kMaxPurposeBytes = 128;
  if (purpose.empty() || purpose.size() > kMaxPurposeBytes) {
    return qcore::result<std::string>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "credential purpose must be 1..128 bytes", "qcore.security"));
  }
  if (purpose.find("..") != std::string_view::npos) {
    return qcore::result<std::string>::err(qcore::make_error(
        qcore::errors::kInvalidArgument,
        "credential purpose must not contain '..'", "qcore.security"));
  }
  std::size_t i = 0;
  while (i < purpose.size()) {
    const auto b0 = static_cast<unsigned char>(purpose[i]);
    if (b0 < 0x20U || b0 == 0x7FU || purpose[i] == '\\') {
      return qcore::result<std::string>::err(qcore::make_error(
          qcore::errors::kInvalidArgument,
          "credential purpose contains disallowed control or backslash "
          "character",
          "qcore.security"));
    }
    if (b0 < 0x80U) {
      ++i;
      continue;
    }
    std::size_t extra = 0;
    std::uint32_t cp = 0;
    if (b0 >= 0xC2U && b0 <= 0xDFU) {
      extra = 1;
      cp = b0 & 0x1FU;
    } else if (b0 >= 0xE0U && b0 <= 0xEFU) {
      extra = 2;
      cp = b0 & 0x0FU;
    } else if (b0 >= 0xF0U && b0 <= 0xF4U) {
      extra = 3;
      cp = b0 & 0x07U;
    } else {
      return qcore::result<std::string>::err(qcore::make_error(
          qcore::errors::kInvalidArgument,
          "credential purpose is not valid UTF-8", "qcore.security"));
    }
    if (i + extra >= purpose.size()) {
      return qcore::result<std::string>::err(qcore::make_error(
          qcore::errors::kInvalidArgument,
          "credential purpose is not valid UTF-8", "qcore.security"));
    }
    for (std::size_t k = 1; k <= extra; ++k) {
      const auto bk = static_cast<unsigned char>(purpose[i + k]);
      if ((bk & 0xC0U) != 0x80U) {
        return qcore::result<std::string>::err(qcore::make_error(
            qcore::errors::kInvalidArgument,
            "credential purpose is not valid UTF-8", "qcore.security"));
      }
      cp = (cp << 6U) | (bk & 0x3FU);
    }
    if ((extra == 2 && (cp < 0x800U || (cp >= 0xD800U && cp <= 0xDFFFU))) ||
        (extra == 3 && (cp < 0x10000U || cp > 0x10FFFFU))) {
      return qcore::result<std::string>::err(qcore::make_error(
          qcore::errors::kInvalidArgument,
          "credential purpose is not valid UTF-8", "qcore.security"));
    }
    i += extra + 1;
  }
  std::string target("QASSIMZ/");
  target.append(purpose);
  return qcore::result<std::string>::ok(std::move(target));
}

}  // namespace qcore::security
