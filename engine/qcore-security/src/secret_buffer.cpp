// qcore::security::secret_buffer implementation (Phase 05 PR 2).
#include "qcore/security/secret_buffer.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <new>
#include <utility>

#include "qcore/error.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace qcore::security {

void secure_zero(void* ptr, std::size_t size) noexcept {
  if (ptr == nullptr || size == 0) {
    return;
  }
#ifdef _WIN32
  ::SecureZeroMemory(ptr, size);
#else
  volatile auto* bytes = static_cast<volatile std::uint8_t*>(ptr);
  for (std::size_t i = 0; i < size; ++i) {
    bytes[i] = 0;
  }
  std::atomic_signal_fence(std::memory_order_seq_cst);
#endif
}

secret_buffer::secret_buffer(std::unique_ptr<std::uint8_t[]> storage,
                             std::size_t size) noexcept
    : data_(std::move(storage)), size_(size) {}

secret_buffer::~secret_buffer() noexcept { reset(); }

secret_buffer::secret_buffer(secret_buffer&& other) noexcept
    : data_(std::move(other.data_)), size_(std::exchange(other.size_, 0)) {}

secret_buffer& secret_buffer::operator=(secret_buffer&& other) noexcept {
  if (this != &other) {
    reset();
    data_ = std::move(other.data_);
    size_ = std::exchange(other.size_, 0);
  }
  return *this;
}

qcore::result<secret_buffer> secret_buffer::from_bytes(
    std::span<const std::uint8_t> input) {
  if (input.empty()) {
    return qcore::result<secret_buffer>::ok(secret_buffer{});
  }
  std::unique_ptr<std::uint8_t[]> storage(
      new (std::nothrow) std::uint8_t[input.size()]);
  if (!storage) {
    return qcore::result<secret_buffer>::err(qcore::make_error(
        qcore::errors::kInternal,
        "failed to allocate heap storage for secret_buffer",
        "qcore.security"));
  }
  std::copy(input.begin(), input.end(), storage.get());
  return qcore::result<secret_buffer>::ok(
      secret_buffer(std::move(storage), input.size()));
}

std::span<const std::uint8_t> secret_buffer::bytes() const noexcept {
  if (size_ == 0 || !data_) {
    return {};
  }
  return {data_.get(), size_};
}

void secret_buffer::reset() noexcept {
  if (data_ && size_ > 0) {
    secure_zero(data_.get(), size_);
  }
  data_.reset();
  size_ = 0;
}

}  // namespace qcore::security
