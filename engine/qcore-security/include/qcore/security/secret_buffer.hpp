// qcore::security::secret_buffer — heap-backed, move-only secret holder
// (Phase 05 PR 2).
//
// Security invariants:
//   * Backing storage is always heap-allocated (never inline / no SBO on the
//     stack), reducing accidental capture in MiniDumpNormal thread stacks.
//   * Memory is wiped via secure_zero() (SecureZeroMemory on Windows; volatile
//     byte loop + compiler fence off Windows) on destruction, reset(), and
//     move-assignment overwrite.
//   * Non-copyable; no implicit conversion to string_view or span; not
//     printable. Explicit bytes() accessor is documented for crypto inputs only.
//   * Pure C++20 public header: no <windows.h>.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

#include "qcore/result.hpp"

namespace qcore::security {

// Overwrites `size` bytes starting at `ptr` in a way optimizing compilers
// cannot elide (SecureZeroMemory on Windows; volatile loop + signal fence
// elsewhere). Safe to call with ptr == nullptr or size == 0.
void secure_zero(void* ptr, std::size_t size) noexcept;

class secret_buffer {
 public:
  secret_buffer() noexcept = default;
  ~secret_buffer() noexcept;

  secret_buffer(const secret_buffer&) = delete;
  secret_buffer& operator=(const secret_buffer&) = delete;

  secret_buffer(secret_buffer&& other) noexcept;
  secret_buffer& operator=(secret_buffer&& other) noexcept;

  // Allocates a heap copy of `input`. Empty input produces an empty buffer.
  static qcore::result<secret_buffer> from_bytes(
      std::span<const std::uint8_t> input);

  // Explicit read-only view for cryptographic inputs only. Never log, format,
  // or copy into plain std::string / diagnostic outputs.
  std::span<const std::uint8_t> bytes() const noexcept;

  std::size_t size() const noexcept { return size_; }
  bool empty() const noexcept { return size_ == 0; }

  // Wipes backing memory with secure_zero() and releases it.
  void reset() noexcept;

 private:
  secret_buffer(std::unique_ptr<std::uint8_t[]> storage,
                std::size_t size) noexcept;

  std::unique_ptr<std::uint8_t[]> data_;
  std::size_t size_ = 0;
};

}  // namespace qcore::security
