// GTest suite for qcore::ipc protocol constants and options
// (Phase 04, Step 1). Pins the frozen wire-format constants, the
// option validation, the error codes and the error code strings.
#include "gtest/gtest.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <set>
#include <string_view>

#include "qcore/ipc/protocol.hpp"

namespace {

using namespace qcore::ipc;

TEST(ProtocolConstants, VersionIsOne) {
  EXPECT_EQ(kIpcProtocolVersion, 1);
  EXPECT_EQ(kIpcProtocolVersion, static_cast<std::uint8_t>(1));
}

TEST(ProtocolConstants, MagicIsQipc) {
  ASSERT_EQ(kIpcMagic.size(), 4U);
  EXPECT_EQ(kIpcMagic[0], static_cast<std::uint8_t>('Q'));
  EXPECT_EQ(kIpcMagic[1], static_cast<std::uint8_t>('I'));
  EXPECT_EQ(kIpcMagic[2], static_cast<std::uint8_t>('P'));
  EXPECT_EQ(kIpcMagic[3], static_cast<std::uint8_t>('C'));
}

TEST(ProtocolConstants, Limits) {
  EXPECT_EQ(kDefaultMaxFrameBytes, 1024U * 1024U);
  EXPECT_EQ(kHardMaxFrameBytes, 16U * 1024U * 1024U);
  EXPECT_GT(kHardMaxFrameBytes, kDefaultMaxFrameBytes);
  EXPECT_EQ(kMaxTypeLength, 128U);
  EXPECT_EQ(kSessionTokenBytes, 32U);
  EXPECT_EQ(kEnvelopeFixedBytes, 22U);
}

TEST(ProtocolConstants, KindValues) {
  EXPECT_EQ(static_cast<std::uint8_t>(message_kind::handshake), 1);
  EXPECT_EQ(static_cast<std::uint8_t>(message_kind::request), 2);
  EXPECT_EQ(static_cast<std::uint8_t>(message_kind::response), 3);
  EXPECT_EQ(static_cast<std::uint8_t>(message_kind::event), 4);
  EXPECT_EQ(static_cast<std::uint8_t>(message_kind::heartbeat), 5);
}

TEST(ProtocolConstants, Flags) {
  EXPECT_EQ(kFlagAck, 0x01);
  EXPECT_EQ(kFlagError, 0x02);
  EXPECT_EQ(kFlagReservedMask, 0xFC);
  // Ack and error are distinct bits; neither overlaps the reserved mask.
  EXPECT_EQ(kFlagAck & kFlagReservedMask, 0);
  EXPECT_EQ(kFlagError & kFlagReservedMask, 0);
  EXPECT_EQ(kFlagAck & kFlagError, 0);
}

TEST(ProtocolConstants, ReservedCorrelationId) {
  EXPECT_EQ(kReservedCorrelationId, 0U);
}

TEST(ProtocolConstants, BuiltinTypeNames) {
  EXPECT_EQ(kHandshakeType, "ipc.handshake");
  EXPECT_EQ(kHeartbeatType, "ipc.heartbeat");
}

TEST(ProtocolOptions, DefaultIsValid) {
  const auto result = validate_ipc_options(ipc_options{});
  EXPECT_TRUE(result.has_value());
}

TEST(ProtocolOptions, ZeroMaxFrameIsRejected) {
  const auto result = validate_ipc_options(ipc_options{0});
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, qcore::errors::kInvalidArgument);
}

TEST(ProtocolOptions, HardCapIsValid) {
  const auto result =
      validate_ipc_options(ipc_options{kHardMaxFrameBytes});
  EXPECT_TRUE(result.has_value());
}

TEST(ProtocolOptions, OverHardCapIsRejected) {
  const auto result =
      validate_ipc_options(ipc_options{kHardMaxFrameBytes + 1});
  ASSERT_FALSE(result.has_value());
  EXPECT_EQ(result.error().code, qcore::errors::kInvalidArgument);
}

TEST(ProtocolErrors, CodesAreDistinctAndNonZero) {
  const std::set<int> codes = {
      errors::kIpcBadMagic,
      errors::kIpcUnsupportedVersion,
      errors::kIpcFrameTooLarge,
      errors::kIpcBadEnvelope,
      errors::kIpcHandshakeRequired,
      errors::kIpcUnknownType,
      errors::kIpcBadPayload,
      errors::kIpcHandlerFailed,
      errors::kIpcUnauthorized,
      errors::kIpcTimeout,
      errors::kIpcNotConnected,
      errors::kIpcInvalidToken,
      errors::kIpcPeerMismatch,
      errors::kIpcReconnectExhausted,
  };
  EXPECT_EQ(codes.size(), 14U);
  for (const int code : codes) {
    EXPECT_NE(code, 0);
    EXPECT_NE(code, qcore::errors::kOk);
    EXPECT_NE(code, qcore::errors::kNotFound);
    EXPECT_NE(code, qcore::errors::kInvalidArgument);
    EXPECT_NE(code, qcore::errors::kIoError);
    EXPECT_NE(code, qcore::errors::kUnsupported);
    EXPECT_NE(code, qcore::errors::kInternal);
  }
}

TEST(ProtocolErrors, CodeStrings) {
  // The first three reuse the bridge's v1 strings exactly.
  EXPECT_EQ(kCodeUnknownType, "unknown_type");
  EXPECT_EQ(kCodeBadPayload, "bad_payload");
  EXPECT_EQ(kCodeHandlerFailed, "handler_failed");
  EXPECT_EQ(kCodeUnauthorized, "unauthorized");
  EXPECT_EQ(kCodeHandshakeRequired, "handshake_required");
  EXPECT_EQ(kCodeTimeout, "timeout");
  EXPECT_EQ(kCodeNotConnected, "not_connected");
}

TEST(ProtocolEnvelope, Defaults) {
  const envelope message;
  EXPECT_EQ(message.version, kIpcProtocolVersion);
  EXPECT_EQ(message.kind, message_kind::request);
  EXPECT_EQ(message.flags, 0);
  EXPECT_EQ(message.correlation_id, kReservedCorrelationId);
  EXPECT_TRUE(message.type.empty());
  EXPECT_TRUE(message.payload.empty());
}

}  // namespace
