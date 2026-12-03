// Non-Windows stub implementation of Win32 process hardening APIs
// (Phase 05 PR 1). Keeps headless Linux builds and pure-logic tests green.
#include "qcore/security/process_hardening.hpp"

#include <utility>

#include "qcore/error.hpp"

namespace qcore::security {
namespace {

qcore::error unsupported_error(const char* operation) {
  return qcore::make_error(
      qcore::errors::kUnsupported,
      std::string(operation) + " is only supported on Windows",
      "qcore.security");
}

}  // namespace

unique_file_handle::unique_file_handle(void* native_handle) noexcept
    : handle_(native_handle) {}

unique_file_handle::~unique_file_handle() noexcept { reset(); }

unique_file_handle::unique_file_handle(unique_file_handle&& other) noexcept
    : handle_(other.release()) {}

unique_file_handle& unique_file_handle::operator=(
    unique_file_handle&& other) noexcept {
  if (this != &other) {
    reset(other.release());
  }
  return *this;
}

void* unique_file_handle::release() noexcept {
  return std::exchange(handle_, nullptr);
}

void unique_file_handle::reset(void* native_handle) noexcept {
  handle_ = native_handle;
}

qcore::result<void> harden_dll_loading(dll_search_scope /*scope*/) {
  return qcore::result<void>::err(unsupported_error("harden_dll_loading"));
}

qcore::result<void> secure_data_directory(
    const std::filesystem::path& /*directory*/) {
  return qcore::result<void>::err(unsupported_error("secure_data_directory"));
}

qcore::result<unique_file_handle> open_file_no_reparse(
    const std::filesystem::path& /*path*/, open_file_options /*options*/) {
  return qcore::result<unique_file_handle>::err(
      unsupported_error("open_file_no_reparse"));
}

qcore::result<std::filesystem::path> final_path_of_handle(
    const unique_file_handle& /*handle*/) {
  return qcore::result<std::filesystem::path>::err(
      unsupported_error("final_path_of_handle"));
}

qcore::result<bool> is_handle_within_root(
    const std::filesystem::path& /*root*/,
    const unique_file_handle& /*handle*/) {
  return qcore::result<bool>::err(unsupported_error("is_handle_within_root"));
}

namespace detail {

bool owner_sid_is_trusted(const void* /*owner_sid*/,
                          const void* /*user_sid*/,
                          const void* /*system_sid*/,
                          const void* /*admins_sid*/) {
  return false;  // no SID model off Windows; callers are unsupported anyway
}

}  // namespace detail

}  // namespace qcore::security
