// qcore::ipc framing implementation (Phase 4, Step 1: pure logic).
//
// Little-endian helpers are local (no platform headers): the wire format
// is fixed little-endian regardless of the host byte order.
#include "qcore/ipc/framing.hpp"

#include <algorithm>
#include <cstring>

#include "qcore/error.hpp"

namespace qcore::ipc {
namespace {

constexpr std::size_t kLengthPrefixBytes = 4;

std::uint16_t read_u16_le(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(p[0] |
                                    (static_cast<std::uint16_t>(p[1]) << 8));
}

std::uint32_t read_u32_le(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) |
         (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint64_t read_u64_le(const std::uint8_t* p) {
  std::uint64_t value = 0;
  for (std::size_t i = 0; i < 8; ++i) {
    value |= static_cast<std::uint64_t>(p[i]) << (8 * i);
  }
  return value;
}

void append_u16_le(std::vector<std::uint8_t>* out, std::uint16_t value) {
  out->push_back(static_cast<std::uint8_t>(value & 0xFF));
  out->push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
}

void append_u32_le(std::vector<std::uint8_t>* out, std::uint32_t value) {
  out->push_back(static_cast<std::uint8_t>(value & 0xFF));
  out->push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
  out->push_back(static_cast<std::uint8_t>((value >> 16) & 0xFF));
  out->push_back(static_cast<std::uint8_t>((value >> 24) & 0xFF));
}

void append_u64_le(std::vector<std::uint8_t>* out, std::uint64_t value) {
  for (std::size_t i = 0; i < 8; ++i) {
    out->push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xFF));
  }
}

qcore::error ipc_error(int code, const std::string& message) {
  return qcore::make_error(code, message, "qcore.ipc");
}

bool is_known_kind(std::uint8_t raw) {
  return raw >= static_cast<std::uint8_t>(message_kind::handshake) &&
         raw <= static_cast<std::uint8_t>(message_kind::heartbeat);
}

}  // namespace

qcore::result<void> validate_ipc_options(const ipc_options& options) {
  if (options.max_frame_bytes == 0 ||
      options.max_frame_bytes > kHardMaxFrameBytes) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument,
        "max_frame_bytes must be in [1, 16 MiB]"));
  }
  if (options.max_pending_requests == 0 ||
      options.max_pending_requests > kHardMaxPendingRequests) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument,
        "max_pending_requests must be in [1, 1024]"));
  }
  if (options.max_outbound_bytes == 0 ||
      options.max_outbound_bytes > kHardMaxOutboundBytes) {
    return qcore::result<void>::err(ipc_error(
        qcore::errors::kInvalidArgument,
        "max_outbound_bytes must be in [1, 16 MiB]"));
  }
  return qcore::result<void>::ok();
}

qcore::result<std::vector<std::uint8_t>> encode_frame(
    const envelope& message, const ipc_options& options) {
  const auto options_ok = validate_ipc_options(options);
  if (!options_ok.has_value()) {
    return qcore::result<std::vector<std::uint8_t>>::err(options_ok.error());
  }
  if (message.version != kIpcProtocolVersion) {
    return qcore::result<std::vector<std::uint8_t>>::err(ipc_error(
        qcore::errors::kInvalidArgument, "unsupported envelope version"));
  }
  if (!is_known_kind(static_cast<std::uint8_t>(message.kind))) {
    return qcore::result<std::vector<std::uint8_t>>::err(
        ipc_error(qcore::errors::kInvalidArgument, "unknown message kind"));
  }
  if ((message.flags & kFlagReservedMask) != 0) {
    return qcore::result<std::vector<std::uint8_t>>::err(ipc_error(
        qcore::errors::kInvalidArgument, "reserved flag bits must be 0"));
  }
  if (message.type.empty() || message.type.size() > kMaxTypeLength) {
    return qcore::result<std::vector<std::uint8_t>>::err(ipc_error(
        qcore::errors::kInvalidArgument, "type must be 1..128 bytes"));
  }

  // Frame length: fixed envelope bytes + type + payload. Computed in
  // std::size_t (never narrowed from int) and checked against the
  // configured limit before any byte is written.
  const std::size_t frame_len =
      kEnvelopeFixedBytes + message.type.size() + message.payload.size();
  if (frame_len > options.max_frame_bytes) {
    return qcore::result<std::vector<std::uint8_t>>::err(ipc_error(
        errors::kIpcFrameTooLarge, "frame exceeds max_frame_bytes"));
  }

  std::vector<std::uint8_t> out;
  out.reserve(kLengthPrefixBytes + frame_len);
  append_u32_le(&out, static_cast<std::uint32_t>(frame_len));
  out.insert(out.end(), kIpcMagic.begin(), kIpcMagic.end());
  out.push_back(message.version);
  out.push_back(static_cast<std::uint8_t>(message.kind));
  out.push_back(message.flags);
  out.push_back(0);  // reserved
  append_u64_le(&out, message.correlation_id);
  append_u16_le(&out, static_cast<std::uint16_t>(message.type.size()));
  out.insert(out.end(), message.type.begin(), message.type.end());
  append_u32_le(&out, static_cast<std::uint32_t>(message.payload.size()));
  out.insert(out.end(), message.payload.begin(), message.payload.end());
  return qcore::result<std::vector<std::uint8_t>>::ok(std::move(out));
}

frame_decoder::frame_decoder(ipc_options options) : options_(options) {}

qcore::result<std::vector<envelope>> frame_decoder::feed(
    const std::vector<std::uint8_t>& bytes) {
  return feed(bytes.data(), bytes.size());
}

qcore::result<std::vector<envelope>> frame_decoder::feed(
    const std::uint8_t* data, std::size_t size) {
  if (size > 0 && data == nullptr) {
    return qcore::result<std::vector<envelope>>::err(ipc_error(
        qcore::errors::kInvalidArgument, "feed data is null"));
  }
  const auto options_ok = validate_ipc_options(options_);
  if (!options_ok.has_value()) {
    return qcore::result<std::vector<envelope>>::err(options_ok.error());
  }
  buffer_.insert(buffer_.end(), data, data + size);

  std::vector<envelope> decoded;
  while (true) {
    // Need the 4-byte length prefix before anything can be decided.
    if (buffer_.size() < kLengthPrefixBytes) {
      return qcore::result<std::vector<envelope>>::ok(std::move(decoded));
    }
    const std::uint32_t frame_len = read_u32_le(buffer_.data());
    // Reject an oversize frame from the prefix alone, before buffering
    // its body: a malicious peer cannot force unbounded buffering.
    if (frame_len > options_.max_frame_bytes) {
      buffer_.clear();
      return qcore::result<std::vector<envelope>>::err(ipc_error(
          errors::kIpcFrameTooLarge, "frame exceeds max_frame_bytes"));
    }
    // A frame shorter than the fixed envelope can never become valid,
    // so it is decided from the prefix alone — no waiting for body
    // bytes that cannot save it. If enough body bytes are already
    // buffered to check the magic and they are wrong, the failure is
    // bad magic (trailing garbage); otherwise the frame is too short.
    if (frame_len < kEnvelopeFixedBytes) {
      // Decide BEFORE clearing: the magic check reads the buffer.
      const bool bad_magic =
          frame_len >= kIpcMagic.size() &&
          buffer_.size() >= kLengthPrefixBytes + kIpcMagic.size() &&
          std::memcmp(buffer_.data() + kLengthPrefixBytes,
                      kIpcMagic.data(), kIpcMagic.size()) != 0;
      buffer_.clear();
      if (bad_magic) {
        return qcore::result<std::vector<envelope>>::err(
            ipc_error(errors::kIpcBadMagic, "bad frame magic"));
      }
      return qcore::result<std::vector<envelope>>::err(
          ipc_error(errors::kIpcBadEnvelope,
                    "frame shorter than the fixed envelope"));
    }
    if (buffer_.size() < kLengthPrefixBytes + frame_len) {
      // Incomplete frame: wait for the remaining bytes.
      return qcore::result<std::vector<envelope>>::ok(std::move(decoded));
    }

    // A complete frame is buffered: validate it strictly, in wire order.
    const std::uint8_t* frame = buffer_.data() + kLengthPrefixBytes;
    if (std::memcmp(frame, kIpcMagic.data(), kIpcMagic.size()) != 0) {
      buffer_.clear();
      return qcore::result<std::vector<envelope>>::err(
          ipc_error(errors::kIpcBadMagic, "bad frame magic"));
    }
    const std::uint8_t version = frame[4];
    if (version != kIpcProtocolVersion) {
      buffer_.clear();
      return qcore::result<std::vector<envelope>>::err(ipc_error(
          errors::kIpcUnsupportedVersion, "unsupported protocol version"));
    }
    const std::uint8_t kind_raw = frame[5];
    if (!is_known_kind(kind_raw)) {
      buffer_.clear();
      return qcore::result<std::vector<envelope>>::err(
          ipc_error(errors::kIpcBadEnvelope, "unknown message kind"));
    }
    const std::uint8_t flags = frame[6];
    if ((flags & kFlagReservedMask) != 0) {
      buffer_.clear();
      return qcore::result<std::vector<envelope>>::err(ipc_error(
          errors::kIpcBadEnvelope, "reserved flag bits must be 0"));
    }
    // frame[7] is the reserved byte: required to be 0.
    if (frame[7] != 0) {
      buffer_.clear();
      return qcore::result<std::vector<envelope>>::err(ipc_error(
          errors::kIpcBadEnvelope, "reserved byte must be 0"));
    }
    const std::uint64_t correlation_id = read_u64_le(frame + 8);
    const std::uint16_t type_len = read_u16_le(frame + 16);
    if (type_len == 0 || type_len > kMaxTypeLength) {
      buffer_.clear();
      return qcore::result<std::vector<envelope>>::err(ipc_error(
          errors::kIpcBadEnvelope, "type length must be 1..128 bytes"));
    }
    // Layout after the length prefix: type starts at offset 18, the
    // payload-length field follows the type, and the payload follows
    // that. The three lengths must account for the frame exactly:
    // frame_len == 22 + type_len + payload_len.
    const std::size_t type_offset = 18;
    const std::size_t payload_len_offset = type_offset + type_len;
    // The payload length field must fit inside the frame.
    if (payload_len_offset + 4 > frame_len) {
      buffer_.clear();
      return qcore::result<std::vector<envelope>>::err(ipc_error(
          errors::kIpcBadEnvelope, "type length overruns the frame"));
    }
    const std::uint32_t payload_len =
        read_u32_le(frame + payload_len_offset);
    const std::size_t payload_offset = payload_len_offset + 4;
    if (payload_offset + payload_len != frame_len) {
      buffer_.clear();
      return qcore::result<std::vector<envelope>>::err(ipc_error(
          errors::kIpcBadEnvelope,
          "payload length does not match the frame length"));
    }

    envelope message;
    message.version = version;
    message.kind = static_cast<message_kind>(kind_raw);
    message.flags = flags;
    message.correlation_id = correlation_id;
    message.type.assign(
        reinterpret_cast<const char*>(frame + type_offset), type_len);
    message.payload.assign(frame + payload_offset,
                           frame + payload_offset + payload_len);
    decoded.push_back(std::move(message));

    // Consume the frame (prefix + body) and continue with any bytes
    // that follow — a second frame in the same feed is decoded here.
    buffer_.erase(buffer_.begin(),
                  buffer_.begin() + static_cast<std::ptrdiff_t>(
                                        kLengthPrefixBytes + frame_len));
  }
}

}  // namespace qcore::ipc
