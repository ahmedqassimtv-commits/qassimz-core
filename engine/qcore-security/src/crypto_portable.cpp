// Portable FIPS 180-4 SHA-256 implementation for non-Windows test builds
// (Phase 05 PR 2). Windows builds use CNG BCrypt in src/crypto_win32.cpp.
#include "qcore/security/crypto.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

#include "qcore/security/secret_buffer.hpp"

namespace qcore::security {
namespace {

constexpr std::array<std::uint32_t, 64> kRoundConstants = {
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU,
    0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U, 0xd807aa98U, 0x12835b01U,
    0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U,
    0xc19bf174U, 0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
    0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU, 0x983e5152U,
    0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U,
    0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU,
    0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U,
    0xd6990624U, 0xf40e3585U, 0x106aa070U, 0x19a4c116U, 0x1e376c08U,
    0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU,
    0x682e6ff3U, 0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
    0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

constexpr std::uint32_t rotr32(std::uint32_t value, unsigned int bits) noexcept {
  return (value >> bits) | (value << (32U - bits));
}

void compress_block(std::array<std::uint32_t, 8>& state,
                    const std::uint8_t* block) noexcept {
  std::array<std::uint32_t, 64> w{};
  for (std::size_t i = 0; i < 16; ++i) {
    const std::size_t j = i * 4U;
    w[i] = (static_cast<std::uint32_t>(block[j]) << 24U) |
           (static_cast<std::uint32_t>(block[j + 1U]) << 16U) |
           (static_cast<std::uint32_t>(block[j + 2U]) << 8U) |
           static_cast<std::uint32_t>(block[j + 3U]);
  }
  for (std::size_t i = 16; i < 64; ++i) {
    const std::uint32_t s0 =
        rotr32(w[i - 15U], 7U) ^ rotr32(w[i - 15U], 18U) ^ (w[i - 15U] >> 3U);
    const std::uint32_t s1 =
        rotr32(w[i - 2U], 17U) ^ rotr32(w[i - 2U], 19U) ^ (w[i - 2U] >> 10U);
    w[i] = w[i - 16U] + s0 + w[i - 7U] + s1;
  }

  std::uint32_t a = state[0];
  std::uint32_t b = state[1];
  std::uint32_t c = state[2];
  std::uint32_t d = state[3];
  std::uint32_t e = state[4];
  std::uint32_t f = state[5];
  std::uint32_t g = state[6];
  std::uint32_t h = state[7];

  for (std::size_t i = 0; i < 64; ++i) {
    const std::uint32_t s1 = rotr32(e, 6U) ^ rotr32(e, 11U) ^ rotr32(e, 25U);
    const std::uint32_t ch = (e & f) ^ ((~e) & g);
    const std::uint32_t temp1 = h + s1 + ch + kRoundConstants[i] + w[i];
    const std::uint32_t s0 = rotr32(a, 2U) ^ rotr32(a, 13U) ^ rotr32(a, 22U);
    const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
    const std::uint32_t temp2 = s0 + maj;

    h = g;
    g = f;
    f = e;
    e = d + temp1;
    d = c;
    c = b;
    b = a;
    a = temp1 + temp2;
  }

  state[0] += a;
  state[1] += b;
  state[2] += c;
  state[3] += d;
  state[4] += e;
  state[5] += f;
  state[6] += g;
  state[7] += h;
  secure_zero(w.data(), w.size() * sizeof(std::uint32_t));
}

}  // namespace

qcore::result<sha256_digest> sha256(std::span<const std::uint8_t> data) {
  std::array<std::uint32_t, 8> state = {
      0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
      0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U,
  };

  std::size_t offset = 0;
  while (data.size() - offset >= 64U) {
    compress_block(state, data.data() + offset);
    offset += 64U;
  }

  std::array<std::uint8_t, 64> tail{};
  const std::size_t rem = data.size() - offset;
  for (std::size_t i = 0; i < rem; ++i) {
    tail[i] = data[offset + i];
  }
  tail[rem] = 0x80U;

  if (rem >= 56U) {
    compress_block(state, tail.data());
    tail.fill(0);
  }

  const std::uint64_t bit_len = static_cast<std::uint64_t>(data.size()) * 8ULL;
  for (std::size_t i = 0; i < 8; ++i) {
    tail[63U - i] = static_cast<std::uint8_t>((bit_len >> (i * 8U)) & 0xFFU);
  }
  compress_block(state, tail.data());

  sha256_digest digest{};
  for (std::size_t i = 0; i < 8; ++i) {
    digest[i * 4U] = static_cast<std::uint8_t>((state[i] >> 24U) & 0xFFU);
    digest[i * 4U + 1U] = static_cast<std::uint8_t>((state[i] >> 16U) & 0xFFU);
    digest[i * 4U + 2U] = static_cast<std::uint8_t>((state[i] >> 8U) & 0xFFU);
    digest[i * 4U + 3U] = static_cast<std::uint8_t>(state[i] & 0xFFU);
  }
  secure_zero(tail.data(), tail.size());
  secure_zero(state.data(), state.size() * sizeof(std::uint32_t));
  return qcore::result<sha256_digest>::ok(digest);
}

}  // namespace qcore::security
