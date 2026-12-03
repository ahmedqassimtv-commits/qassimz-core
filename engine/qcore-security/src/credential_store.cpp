// Portable credential target-name validation (Phase 05 PR 2).
#include "qcore/security/credential_store.hpp"

#include <cstddef>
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
  for (const char ch : purpose) {
    const auto uc = static_cast<unsigned char>(ch);
    if (uc < 0x20U || uc == 0x7FU || ch == '\\') {
      return qcore::result<std::string>::err(qcore::make_error(
          qcore::errors::kInvalidArgument,
          "credential purpose contains disallowed control or backslash "
          "character",
          "qcore.security"));
    }
  }
  std::string target("QASSIMZ/");
  target.append(purpose);
  return qcore::result<std::string>::ok(std::move(target));
}

}  // namespace qcore::security
