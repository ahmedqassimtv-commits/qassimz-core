// Windows CNG (BCrypt) SHA-256 implementation (Phase 05 PR 2).
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <bcrypt.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/security/crypto.hpp"
#include "qcore/security/errors.hpp"
#include "qcore/security/secret_buffer.hpp"

namespace qcore::security {
namespace {

struct alg_handle_guard {
  BCRYPT_ALG_HANDLE handle = nullptr;
  alg_handle_guard() noexcept = default;
  ~alg_handle_guard() noexcept {
    if (handle != nullptr) {
      static_cast<void>(::BCryptCloseAlgorithmProvider(handle, 0));
      handle = nullptr;
    }
  }
  alg_handle_guard(const alg_handle_guard&) = delete;
  alg_handle_guard& operator=(const alg_handle_guard&) = delete;
  alg_handle_guard(alg_handle_guard&&) = delete;
  alg_handle_guard& operator=(alg_handle_guard&&) = delete;
};

struct hash_handle_guard {
  BCRYPT_HASH_HANDLE handle = nullptr;
  hash_handle_guard() noexcept = default;
  ~hash_handle_guard() noexcept {
    if (handle != nullptr) {
      static_cast<void>(::BCryptDestroyHash(handle));
      handle = nullptr;
    }
  }
  hash_handle_guard(const hash_handle_guard&) = delete;
  hash_handle_guard& operator=(const hash_handle_guard&) = delete;
  hash_handle_guard(hash_handle_guard&&) = delete;
  hash_handle_guard& operator=(hash_handle_guard&&) = delete;
};

qcore::error ntstatus_error(const std::string& what, NTSTATUS status) {
  return qcore::make_error(
      errors::kSecurityCryptoFailed,
      what + " (ntstatus=" + std::to_string(static_cast<long>(status)) + ")",
      "qcore.security");
}

}  // namespace

qcore::result<sha256_digest> sha256(std::span<const std::uint8_t> data) {
  alg_handle_guard alg;
  NTSTATUS status = ::BCryptOpenAlgorithmProvider(
      &alg.handle, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
  if (!BCRYPT_SUCCESS(status)) {
    return qcore::result<sha256_digest>::err(
        ntstatus_error("BCryptOpenAlgorithmProvider(SHA256) failed", status));
  }

  DWORD hash_obj_size = 0;
  DWORD prop_written = 0;
  status = ::BCryptGetProperty(
      alg.handle, BCRYPT_OBJECT_LENGTH,
      reinterpret_cast<PUCHAR>(&hash_obj_size), sizeof(hash_obj_size),
      &prop_written, 0);
  if (!BCRYPT_SUCCESS(status) || hash_obj_size == 0) {
    return qcore::result<sha256_digest>::err(
        ntstatus_error("BCryptGetProperty(OBJECT_LENGTH) failed", status));
  }

  std::vector<std::uint8_t> hash_object(static_cast<std::size_t>(hash_obj_size));
  hash_handle_guard hash;
  status = ::BCryptCreateHash(alg.handle, &hash.handle, hash_object.data(),
                              hash_obj_size, nullptr, 0, 0);
  if (!BCRYPT_SUCCESS(status)) {
    return qcore::result<sha256_digest>::err(
        ntstatus_error("BCryptCreateHash failed", status));
  }

  // Feed in bounded chunks so ULONG never overflows on >4 GiB buffers and
  // BCryptHashData receives a mutable PUCHAR copy when needed without
  // const_cast (CI_GUARDRAILS §6.2).
  constexpr std::size_t kChunkBytes = 65536;
  std::vector<std::uint8_t> chunk;
  std::size_t offset = 0;
  while (offset < data.size()) {
    const std::size_t step = std::min(kChunkBytes, data.size() - offset);
    chunk.assign(data.begin() + static_cast<std::ptrdiff_t>(offset),
                 data.begin() + static_cast<std::ptrdiff_t>(offset + step));
    status = ::BCryptHashData(hash.handle, chunk.data(),
                              static_cast<ULONG>(step), 0);
    secure_zero(chunk.data(), chunk.size());
    if (!BCRYPT_SUCCESS(status)) {
      return qcore::result<sha256_digest>::err(
          ntstatus_error("BCryptHashData failed", status));
    }
    offset += step;
  }

  sha256_digest digest{};
  status = ::BCryptFinishHash(hash.handle, digest.data(),
                              static_cast<ULONG>(digest.size()), 0);
  if (!BCRYPT_SUCCESS(status)) {
    return qcore::result<sha256_digest>::err(
        ntstatus_error("BCryptFinishHash failed", status));
  }
  return qcore::result<sha256_digest>::ok(digest);
}

}  // namespace qcore::security
