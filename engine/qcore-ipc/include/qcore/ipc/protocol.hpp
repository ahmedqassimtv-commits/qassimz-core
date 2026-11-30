// qcore::ipc::protocol — wire protocol constants, the envelope, and the
// IPC error codes (Phase 4, Step 1: pure logic, platform-independent).
//
// Wire frame: u32 LE frame_len (bytes after the length field) + envelope.
// Envelope: magic "QIPC" (4B) | version u8 (=1) | kind u8 | flags u8 |
// reserved u8 (0) | correlation_id u64 LE | type_len u16 LE | type UTF-8
// (1..128 bytes) | payload_len u32 LE | payload bytes (opaque; structure
// is validated, contents are never logged).
//
// The IPC protocol version (kIpcProtocolVersion = 1) is its own constant,
// unrelated to the application version (0.2.0): a version bump of the app
// never changes the wire protocol unless this constant is bumped.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "qcore/error.hpp"
#include "qcore/result.hpp"

namespace qcore::ipc {

// Wire protocol version (explicit, on the wire). Bumping it is a
// deliberate, reviewable change — it is NOT tied to the app version.
inline constexpr std::uint8_t kIpcProtocolVersion = 1;

// Frame magic, checked first on every decode (bad magic = corrupt or
// foreign stream, rejected before any further parsing).
inline constexpr std::array<std::uint8_t, 4> kIpcMagic{{'Q', 'I', 'P', 'C'}};

// Frame size limits: default 1 MiB, configurable via ipc_options,
// hard cap 16 MiB (a larger configured limit is rejected, never clamped
// silently).
inline constexpr std::size_t kDefaultMaxFrameBytes = 1024ULL * 1024ULL;
inline constexpr std::size_t kHardMaxFrameBytes = 16ULL * 1024ULL * 1024ULL;

// Pending-request and outbound-queue limits (Step 2, bounded queues):
// defaults 64 pending requests / 4 MiB queued outbound bytes; the hard
// caps are 1024 pending requests / 16 MiB outbound. A configured limit
// of 0 or above the hard cap is rejected at validation, never clamped.
inline constexpr std::size_t kDefaultMaxPendingRequests = 64;
inline constexpr std::size_t kHardMaxPendingRequests = 1024;
inline constexpr std::size_t kDefaultMaxOutboundBytes = 4ULL * 1024ULL * 1024ULL;
inline constexpr std::size_t kHardMaxOutboundBytes = 16ULL * 1024ULL * 1024ULL;

// Type names are 1..128 bytes (a zero-length or over-long type is a
// malformed envelope).
inline constexpr std::size_t kMaxTypeLength = 128;

// Session tokens are exactly 32 raw bytes (handshake payload).
inline constexpr std::size_t kSessionTokenBytes = 32;

// Envelope flags: bit0 = ack, bit1 = error; bits 2..7 are reserved and
// must be 0 on the wire (a set reserved bit is a malformed envelope).
inline constexpr std::uint8_t kFlagAck = 0x01;
inline constexpr std::uint8_t kFlagError = 0x02;
inline constexpr std::uint8_t kFlagReservedMask = 0xFC;

enum class message_kind : std::uint8_t {
  handshake = 1,
  request = 2,
  response = 3,
  event = 4,
  heartbeat = 5,
};

// Reserved correlation id: handshake, heartbeat and events carry id 0.
// Requests use per-channel monotonic ids starting at 1; responses echo
// the request id.
inline constexpr std::uint64_t kReservedCorrelationId = 0;

// Type names for the two built-in frame kinds. Handshake frames carry
// the 32-byte session token as payload; heartbeat frames carry an empty
// payload.
inline constexpr std::string_view kHandshakeType = "ipc.handshake";
inline constexpr std::string_view kHeartbeatType = "ipc.heartbeat";

// Fixed part of one envelope on the wire (magic 4 + version 1 + kind 1
// + flags 1 + reserved 1 + correlation id 8 + type length 2 +
// payload length 4). A frame shorter than this is malformed.
inline constexpr std::size_t kEnvelopeFixedBytes = 22;

struct envelope {
  std::uint8_t version = kIpcProtocolVersion;
  message_kind kind = message_kind::request;
  std::uint8_t flags = 0;
  std::uint64_t correlation_id = kReservedCorrelationId;
  std::string type;
  std::vector<std::uint8_t> payload;
};

struct ipc_options {
  std::size_t max_frame_bytes = kDefaultMaxFrameBytes;
  // Bounded queues (Step 2): a pending-request cap and an outbound-byte
  // cap. Both are validated (see validate_ipc_options): 0 or above the
  // hard cap is rejected, never silently clamped.
  std::size_t max_pending_requests = kDefaultMaxPendingRequests;
  std::size_t max_outbound_bytes = kDefaultMaxOutboundBytes;
};

// Validates an ipc_options value: max_frame_bytes must be in
// [1, kHardMaxFrameBytes], max_pending_requests in
// [1, kHardMaxPendingRequests], max_outbound_bytes in
// [1, kHardMaxOutboundBytes]. Returns err(kInvalidArgument) otherwise.
qcore::result<void> validate_ipc_options(const ipc_options& options);

namespace errors {

// IPC error codes (1000+ range; the base codes 0..5 live in
// qcore::errors). Same pattern as the host's kErrorWebView2RuntimeMissing.
inline constexpr int kIpcBadMagic = 1001;
inline constexpr int kIpcUnsupportedVersion = 1002;
inline constexpr int kIpcFrameTooLarge = 1003;
inline constexpr int kIpcBadEnvelope = 1004;
inline constexpr int kIpcHandshakeRequired = 1005;
inline constexpr int kIpcUnknownType = 1006;
inline constexpr int kIpcBadPayload = 1007;
inline constexpr int kIpcHandlerFailed = 1008;
inline constexpr int kIpcUnauthorized = 1009;
inline constexpr int kIpcTimeout = 1010;
inline constexpr int kIpcNotConnected = 1011;
inline constexpr int kIpcInvalidToken = 1012;
inline constexpr int kIpcPeerMismatch = 1013;
inline constexpr int kIpcReconnectExhausted = 1014;
inline constexpr int kIpcCancelled = 1015;
inline constexpr int kIpcTooManyPending = 1016;
inline constexpr int kIpcOutboundFull = 1017;
inline constexpr int kIpcTransportError = 1018;

}  // namespace errors

// Error code strings carried in error-response payloads. The first three
// reuse the bridge's v1 strings exactly (bridge.hpp §6); the rest are
// IPC-specific.
inline constexpr std::string_view kCodeUnknownType = "unknown_type";
inline constexpr std::string_view kCodeBadPayload = "bad_payload";
inline constexpr std::string_view kCodeHandlerFailed = "handler_failed";
inline constexpr std::string_view kCodeUnauthorized = "unauthorized";
inline constexpr std::string_view kCodeHandshakeRequired = "handshake_required";
inline constexpr std::string_view kCodeTimeout = "timeout";
inline constexpr std::string_view kCodeNotConnected = "not_connected";
inline constexpr std::string_view kCodeCancelled = "cancelled";
inline constexpr std::string_view kCodeTooManyPending = "too_many_pending";
inline constexpr std::string_view kCodeOutboundFull = "outbound_full";
inline constexpr std::string_view kCodeTransportError = "transport_error";

}  // namespace qcore::ipc
