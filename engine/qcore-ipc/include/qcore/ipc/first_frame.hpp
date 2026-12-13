#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

namespace qcore::ipc {

inline constexpr std::string_view kFirstFrameRequestType = "media.first_frame";
inline constexpr std::uint32_t kFirstFrameOutputCapacity = 8U * 1024U * 1024U;
inline constexpr std::uint32_t kFirstFrameMaxDimension = 1920U;
inline constexpr std::uint64_t kFirstFrameMaxInput = 2ULL * 1024ULL * 1024ULL * 1024ULL;

// Local host-worker protocol, not the WebView bridge. Values are meaningful
// only in the authenticated worker launch to which the handles were granted.
struct first_frame_grant {
  std::uint64_t input_handle = 0;
  std::uint64_t output_section = 0;
};

struct first_frame_reply {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint32_t png_size = 0;
};

namespace detail {

template <typename UInt>
constexpr void first_frame_write_le(std::span<std::uint8_t> buffer, UInt value) {
  for (auto& byte : buffer) {
    byte = static_cast<std::uint8_t>(value & 0xffU);
    value >>= 8U;
  }
}

template <typename UInt>
constexpr UInt first_frame_read_le(std::span<const std::uint8_t> buffer) {
  UInt value = 0;
  for (auto index = buffer.size(); index != 0U; --index) {
    value = static_cast<UInt>((value << 8U) | buffer[index - 1U]);
  }
  return value;
}

}  // namespace detail

[[nodiscard]] inline std::array<std::uint8_t, 16> encode_first_frame_grant(
    first_frame_grant grant) {
  std::array<std::uint8_t, 16> bytes{};
  std::span<std::uint8_t> span(bytes);
  detail::first_frame_write_le(span.first<8>(), grant.input_handle);
  detail::first_frame_write_le(span.last<8>(), grant.output_section);
  return bytes;
}

[[nodiscard]] inline std::optional<first_frame_grant> parse_first_frame_grant(
    std::span<const std::uint8_t> bytes) {
  if (bytes.size() != 16U) {
    return std::nullopt;
  }
  const first_frame_grant grant{
      detail::first_frame_read_le<std::uint64_t>(bytes.first<8>()),
      detail::first_frame_read_le<std::uint64_t>(bytes.last<8>())};
  // User-mode HANDLEs from DuplicateHandle are valid local kernel handles,
  // not Win32 pseudo-handles; zero, all-bits-one, and aliases are invalid.
  if (grant.input_handle == 0U || grant.output_section == 0U ||
      grant.input_handle > 0x7fffffffffffffffULL ||
      grant.output_section > 0x7fffffffffffffffULL ||
      grant.input_handle == grant.output_section) {
    return std::nullopt;
  }
  return grant;
}

[[nodiscard]] inline std::array<std::uint8_t, 12> encode_first_frame_reply(
    first_frame_reply reply) {
  std::array<std::uint8_t, 12> bytes{};
  std::span<std::uint8_t> span(bytes);
  detail::first_frame_write_le(span.first<4>(), reply.width);
  detail::first_frame_write_le(span.subspan<4, 4>(), reply.height);
  detail::first_frame_write_le(span.last<4>(), reply.png_size);
  return bytes;
}

[[nodiscard]] inline std::optional<first_frame_reply> parse_first_frame_reply(
    std::span<const std::uint8_t> bytes) {
  if (bytes.size() != 12U) {
    return std::nullopt;
  }
  const first_frame_reply reply{
      detail::first_frame_read_le<std::uint32_t>(bytes.first<4>()),
      detail::first_frame_read_le<std::uint32_t>(bytes.subspan<4, 4>()),
      detail::first_frame_read_le<std::uint32_t>(bytes.last<4>())};
  if (reply.width == 0U || reply.height == 0U || reply.png_size == 0U ||
      reply.width > kFirstFrameMaxDimension || reply.height > kFirstFrameMaxDimension ||
      reply.png_size > kFirstFrameOutputCapacity) {
    return std::nullopt;
  }
  return reply;
}

}  // namespace qcore::ipc
