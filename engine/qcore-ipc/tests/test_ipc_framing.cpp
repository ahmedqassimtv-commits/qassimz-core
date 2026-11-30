// GTest suite for qcore::ipc framing (Phase 04, Step 1). Pins the
// length-prefixed wire encoding, the strict incremental decoder
// (split feeds, bad magic/version, oversize, truncated, trailing
// garbage) and the envelope validation on encode and decode.
#include "gtest/gtest.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "qcore/ipc/framing.hpp"
#include "qcore/ipc/protocol.hpp"

namespace {

using namespace qcore::ipc;

// Wire offsets inside one frame (length prefix excluded):
// [0..3] magic, [4] version, [5] kind, [6] flags, [7] reserved,
// [8..15] correlation id, [16..17] type length, [18..] type.
constexpr std::size_t kWireVersionOffset = 4 + 4;
constexpr std::size_t kWireKindOffset = 4 + 5;
constexpr std::size_t kWireFlagsOffset = 4 + 6;
constexpr std::size_t kWireReservedOffset = 4 + 7;
constexpr std::size_t kWireMagicOffset = 4;

envelope MakeEnvelope(message_kind kind, std::uint64_t id,
                      const std::string& type,
                      std::vector<std::uint8_t> payload = {}) {
  envelope message;
  message.kind = kind;
  message.flags = 0;
  message.correlation_id = id;
  message.type = type;
  message.payload = std::move(payload);
  return message;
}

// Encodes `message`; the test fails if encoding fails.
std::vector<std::uint8_t> MustEncode(const envelope& message,
                                     const ipc_options& options = {}) {
  auto encoded = encode_frame(message, options);
  EXPECT_TRUE(encoded.has_value()) << encoded.error().to_string();
  if (!encoded.has_value()) {
    return {};
  }
  return std::move(encoded).take_value();
}

// Feeds `bytes` to `decoder`; the test fails if decoding fails.
std::vector<envelope> MustFeed(frame_decoder& decoder,
                               const std::vector<std::uint8_t>& bytes) {
  auto decoded = decoder.feed(bytes);
  EXPECT_TRUE(decoded.has_value()) << decoded.error().to_string();
  if (!decoded.has_value()) {
    return {};
  }
  return std::move(decoded).take_value();
}

TEST(FramingRoundTrip, AllKinds) {
  const std::vector<message_kind> kinds = {
      message_kind::handshake, message_kind::request,
      message_kind::response, message_kind::event,
      message_kind::heartbeat,
  };
  for (const message_kind kind : kinds) {
    const std::vector<std::uint8_t> payload = {1, 2, 3, 4, 5};
    const envelope sent = MakeEnvelope(kind, 42, "test.kind", payload);
    const std::vector<std::uint8_t> bytes = MustEncode(sent);
    frame_decoder decoder;
    const std::vector<envelope> decoded = MustFeed(decoder, bytes);
    ASSERT_EQ(decoded.size(), 1U);
    const envelope& got = decoded[0];
    EXPECT_EQ(got.version, kIpcProtocolVersion);
    EXPECT_EQ(got.kind, kind);
    EXPECT_EQ(got.flags, 0);
    EXPECT_EQ(got.correlation_id, 42U);
    EXPECT_EQ(got.type, "test.kind");
    EXPECT_EQ(got.payload, payload);
  }
}

TEST(FramingRoundTrip, EmptyPayload) {
  const envelope sent = MakeEnvelope(message_kind::request, 1, "x", {});
  const std::vector<std::uint8_t> bytes = MustEncode(sent);
  frame_decoder decoder;
  const std::vector<envelope> decoded = MustFeed(decoder, bytes);
  ASSERT_EQ(decoded.size(), 1U);
  EXPECT_TRUE(decoded[0].payload.empty());
}

TEST(FramingRoundTrip, FlagsPreserved) {
  envelope sent = MakeEnvelope(message_kind::response, 7, "r", {9});
  sent.flags = kFlagAck;
  const std::vector<std::uint8_t> bytes = MustEncode(sent);
  frame_decoder decoder;
  const std::vector<envelope> decoded = MustFeed(decoder, bytes);
  ASSERT_EQ(decoded.size(), 1U);
  EXPECT_EQ(decoded[0].flags, kFlagAck);
}

TEST(FramingSplitFeed, ByteByByte) {
  const envelope sent =
      MakeEnvelope(message_kind::request, 3, "split", {10, 20, 30});
  const std::vector<std::uint8_t> bytes = MustEncode(sent);
  frame_decoder decoder;
  for (std::size_t i = 0; i + 1 < bytes.size(); ++i) {
    const std::vector<envelope> decoded =
        MustFeed(decoder, std::vector<std::uint8_t>{bytes[i]});
    EXPECT_TRUE(decoded.empty());
  }
  const std::vector<envelope> decoded =
      MustFeed(decoder, std::vector<std::uint8_t>{bytes.back()});
  ASSERT_EQ(decoded.size(), 1U);
  EXPECT_EQ(decoded[0].type, "split");
  EXPECT_EQ(decoded[0].payload, std::vector<std::uint8_t>({10, 20, 30}));
}

TEST(FramingSplitFeed, TwoFramesOneFeed) {
  const std::vector<std::uint8_t> first =
      MustEncode(MakeEnvelope(message_kind::request, 1, "one", {1}));
  const std::vector<std::uint8_t> second =
      MustEncode(MakeEnvelope(message_kind::event, 0, "two", {2, 3}));
  std::vector<std::uint8_t> bytes = first;
  bytes.insert(bytes.end(), second.begin(), second.end());
  frame_decoder decoder;
  const std::vector<envelope> decoded = MustFeed(decoder, bytes);
  ASSERT_EQ(decoded.size(), 2U);
  EXPECT_EQ(decoded[0].type, "one");
  EXPECT_EQ(decoded[1].type, "two");
  EXPECT_EQ(decoder.buffered_bytes(), 0U);
}

TEST(FramingSplitFeed, PartialLengthPrefixThenRest) {
  const envelope sent = MakeEnvelope(message_kind::request, 5, "p", {7});
  const std::vector<std::uint8_t> bytes = MustEncode(sent);
  frame_decoder decoder;
  const std::vector<envelope> first =
      MustFeed(decoder, std::vector<std::uint8_t>(bytes.begin(),
                                                  bytes.begin() + 2));
  EXPECT_TRUE(first.empty());
  EXPECT_EQ(decoder.buffered_bytes(), 2U);
  const std::vector<envelope> second = MustFeed(
      decoder, std::vector<std::uint8_t>(bytes.begin() + 2, bytes.end()));
  ASSERT_EQ(second.size(), 1U);
  EXPECT_EQ(second[0].correlation_id, 5U);
}

TEST(FramingStrict, BadMagic) {
  std::vector<std::uint8_t> bytes =
      MustEncode(MakeEnvelope(message_kind::request, 1, "m", {}));
  bytes[kWireMagicOffset] = static_cast<std::uint8_t>('X');
  frame_decoder decoder;
  const auto decoded = decoder.feed(bytes);
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code, errors::kIpcBadMagic);
}

TEST(FramingStrict, BadVersion) {
  std::vector<std::uint8_t> bytes =
      MustEncode(MakeEnvelope(message_kind::request, 1, "v", {}));
  bytes[kWireVersionOffset] = 2;
  frame_decoder decoder;
  const auto decoded = decoder.feed(bytes);
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code, errors::kIpcUnsupportedVersion);
}

TEST(FramingStrict, UnknownKindOnDecode) {
  std::vector<std::uint8_t> bytes =
      MustEncode(MakeEnvelope(message_kind::request, 1, "k", {}));
  bytes[kWireKindOffset] = 6;
  frame_decoder decoder;
  const auto decoded = decoder.feed(bytes);
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code, errors::kIpcBadEnvelope);
}

TEST(FramingStrict, ReservedFlagOnDecode) {
  std::vector<std::uint8_t> bytes =
      MustEncode(MakeEnvelope(message_kind::request, 1, "f", {}));
  bytes[kWireFlagsOffset] = 0x04;
  frame_decoder decoder;
  const auto decoded = decoder.feed(bytes);
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code, errors::kIpcBadEnvelope);
}

TEST(FramingStrict, ReservedByteOnDecode) {
  std::vector<std::uint8_t> bytes =
      MustEncode(MakeEnvelope(message_kind::request, 1, "r", {}));
  bytes[kWireReservedOffset] = 1;
  frame_decoder decoder;
  const auto decoded = decoder.feed(bytes);
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code, errors::kIpcBadEnvelope);
}

TEST(FramingStrict, FrameShorterThanFixedEnvelope) {
  // Length prefix claims 10 bytes: less than the 22 fixed bytes.
  const std::vector<std::uint8_t> bytes = {10, 0, 0, 0, 'Q', 'I',
                                           'P', 'C', 1,  2};
  frame_decoder decoder;
  const auto decoded = decoder.feed(bytes);
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code, errors::kIpcBadEnvelope);
}

TEST(FramingStrict, TrailingGarbageAfterValidFrame) {
  std::vector<std::uint8_t> bytes =
      MustEncode(MakeEnvelope(message_kind::request, 1, "ok", {}));
  // A garbage frame: length 4 + four non-magic bytes.
  const std::vector<std::uint8_t> garbage = {4, 0, 0, 0, 'X', 'X', 'X',
                                             'X'};
  bytes.insert(bytes.end(), garbage.begin(), garbage.end());
  frame_decoder decoder;
  const auto decoded = decoder.feed(bytes);
  // Strict: the whole feed fails; the valid frame is not trusted.
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code, errors::kIpcBadMagic);
}

TEST(FramingStrict, DecoderRecoversAfterReset) {
  std::vector<std::uint8_t> bad =
      MustEncode(MakeEnvelope(message_kind::request, 1, "m", {}));
  bad[kWireMagicOffset] = static_cast<std::uint8_t>('X');
  frame_decoder decoder;
  const auto failed = decoder.feed(bad);
  EXPECT_FALSE(failed.has_value());
  decoder.reset();
  const std::vector<std::uint8_t> good =
      MustEncode(MakeEnvelope(message_kind::request, 2, "good", {1}));
  const std::vector<envelope> decoded = MustFeed(decoder, good);
  ASSERT_EQ(decoded.size(), 1U);
  EXPECT_EQ(decoded[0].type, "good");
}

TEST(FramingLimits, OversizeEncode) {
  const std::vector<std::uint8_t> big(kDefaultMaxFrameBytes, 0xAB);
  const envelope sent =
      MakeEnvelope(message_kind::request, 1, "big", big);
  const auto encoded = encode_frame(sent);
  ASSERT_FALSE(encoded.has_value());
  EXPECT_EQ(encoded.error().code, errors::kIpcFrameTooLarge);
}

TEST(FramingLimits, OversizeFeedFailsOnPrefixAlone) {
  // Length prefix claims 2 MiB; no body follows. The decoder must
  // fail immediately instead of buffering a 2 MiB body.
  const std::uint32_t claimed = 2U * 1024U * 1024U;
  const std::vector<std::uint8_t> bytes = {
      static_cast<std::uint8_t>(claimed & 0xFF),
      static_cast<std::uint8_t>((claimed >> 8) & 0xFF),
      static_cast<std::uint8_t>((claimed >> 16) & 0xFF),
      static_cast<std::uint8_t>((claimed >> 24) & 0xFF)};
  frame_decoder decoder;
  const auto decoded = decoder.feed(bytes);
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code, errors::kIpcFrameTooLarge);
}

TEST(FramingLimits, ExactMaxFrameOk) {
  // Frame = 22 fixed + 1 type byte + payload. max = 64 => payload 41.
  const ipc_options options{64};
  const std::vector<std::uint8_t> payload(41, 0x5A);
  const envelope sent = MakeEnvelope(message_kind::request, 1, "t", payload);
  const std::vector<std::uint8_t> bytes = MustEncode(sent, options);
  EXPECT_EQ(bytes.size(), 4U + 64U);
  frame_decoder decoder(options);
  const std::vector<envelope> decoded = MustFeed(decoder, bytes);
  ASSERT_EQ(decoded.size(), 1U);
  EXPECT_EQ(decoded[0].payload, payload);
}

TEST(FramingLimits, OneByteOverMaxFails) {
  const ipc_options options{64};
  const std::vector<std::uint8_t> payload(42, 0x5A);
  const envelope sent = MakeEnvelope(message_kind::request, 1, "t", payload);
  const auto encoded = encode_frame(sent, options);
  ASSERT_FALSE(encoded.has_value());
  EXPECT_EQ(encoded.error().code, errors::kIpcFrameTooLarge);
}

TEST(FramingLimits, CustomMaxFrameOnDecoder) {
  // Encoded under the 1 MiB default, decoded under a 64 KiB limit.
  // The multiplication is done in std::size_t: an int multiplication
  // widened into the vector size would trip
  // bugprone-implicit-widening-of-multiplication-result.
  const std::vector<std::uint8_t> payload(
      static_cast<std::size_t>(100) * 1024, 0x11);
  const std::vector<std::uint8_t> bytes = MustEncode(
      MakeEnvelope(message_kind::request, 1, "t", payload));
  frame_decoder decoder(ipc_options{static_cast<std::size_t>(64) * 1024});
  const auto decoded = decoder.feed(bytes);
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code, errors::kIpcFrameTooLarge);
}

TEST(FramingValidation, EmptyTypeRejected) {
  const auto encoded =
      encode_frame(MakeEnvelope(message_kind::request, 1, "", {}));
  ASSERT_FALSE(encoded.has_value());
  EXPECT_EQ(encoded.error().code, qcore::errors::kInvalidArgument);
}

TEST(FramingValidation, TypeTooLongRejected) {
  const auto encoded = encode_frame(
      MakeEnvelope(message_kind::request, 1, std::string(129, 'a'), {}));
  ASSERT_FALSE(encoded.has_value());
  EXPECT_EQ(encoded.error().code, qcore::errors::kInvalidArgument);
}

TEST(FramingValidation, TypeMaxLengthOk) {
  const std::vector<std::uint8_t> bytes = MustEncode(MakeEnvelope(
      message_kind::request, 1, std::string(128, 'a'), {}));
  frame_decoder decoder;
  const std::vector<envelope> decoded = MustFeed(decoder, bytes);
  ASSERT_EQ(decoded.size(), 1U);
  EXPECT_EQ(decoded[0].type.size(), 128U);
}

TEST(FramingValidation, ReservedFlagsRejectedOnEncode) {
  envelope sent = MakeEnvelope(message_kind::request, 1, "f", {});
  sent.flags = 0x04;
  const auto encoded = encode_frame(sent);
  ASSERT_FALSE(encoded.has_value());
  EXPECT_EQ(encoded.error().code, qcore::errors::kInvalidArgument);
}

TEST(FramingValidation, UnknownKindRejectedOnEncode) {
  envelope sent = MakeEnvelope(message_kind::request, 1, "k", {});
  sent.kind = static_cast<message_kind>(0);
  const auto encoded = encode_frame(sent);
  ASSERT_FALSE(encoded.has_value());
  EXPECT_EQ(encoded.error().code, qcore::errors::kInvalidArgument);
}

TEST(FramingValidation, WrongVersionRejectedOnEncode) {
  envelope sent = MakeEnvelope(message_kind::request, 1, "v", {});
  sent.version = 2;
  const auto encoded = encode_frame(sent);
  ASSERT_FALSE(encoded.has_value());
  EXPECT_EQ(encoded.error().code, qcore::errors::kInvalidArgument);
}

TEST(FramingValidation, EmptyFeedOk) {
  frame_decoder decoder;
  const std::vector<envelope> decoded = MustFeed(decoder, {});
  EXPECT_TRUE(decoded.empty());
  EXPECT_EQ(decoder.buffered_bytes(), 0U);
}

TEST(FramingValidation, NullDataRejected) {
  frame_decoder decoder;
  const auto decoded = decoder.feed(nullptr, 3);
  ASSERT_FALSE(decoded.has_value());
  EXPECT_EQ(decoded.error().code, qcore::errors::kInvalidArgument);
}

}  // namespace
