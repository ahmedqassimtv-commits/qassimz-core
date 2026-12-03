// GTest suite for qcore::ipc framing (Phase 04, Step 1). Pins the
// length-prefixed wire encoding, the strict incremental decoder
// (split feeds, bad magic/version, oversize, truncated, trailing
// garbage) and the envelope validation on encode and decode.
#include "gtest/gtest.h"

#include <chrono>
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

// ---------------------------------------------------------------------------
// Failure latch: the first structural violation latches; every later
// feed() returns that first error verbatim (code + message), nothing
// is buffered, and reset() is the only way out.
// ---------------------------------------------------------------------------

// Proves the latch contract on an already-failed decoder: a valid
// frame still returns the stored first error, then reset() unlatches
// and the same frame decodes.
void ExpectLatched(frame_decoder& decoder, const qcore::error& first) {
  const std::vector<std::uint8_t> good =
      MustEncode(MakeEnvelope(message_kind::request, 99, "good", {7}));
  const auto again = decoder.feed(good);
  ASSERT_FALSE(again.has_value());
  EXPECT_EQ(again.error().code, first.code);
  EXPECT_EQ(again.error().message, first.message);
  EXPECT_EQ(decoder.buffered_bytes(), 0U);
  decoder.reset();
  const std::vector<envelope> decoded = MustFeed(decoder, good);
  ASSERT_EQ(decoded.size(), 1U);
  EXPECT_EQ(decoded[0].correlation_id, 99U);
}

TEST(FramingLatch, OversizeLatches) {
  frame_decoder decoder;
  const std::vector<std::uint8_t> bytes = {0xFF, 0xFF, 0xFF, 0xFF};
  const auto failed = decoder.feed(bytes);
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, errors::kIpcFrameTooLarge);
  EXPECT_EQ(decoder.buffered_bytes(), 0U);
  ExpectLatched(decoder, failed.error());
}

TEST(FramingLatch, BadMagicLatches) {
  std::vector<std::uint8_t> bytes =
      MustEncode(MakeEnvelope(message_kind::request, 1, "m", {}));
  bytes[kWireMagicOffset] = static_cast<std::uint8_t>('X');
  frame_decoder decoder;
  const auto failed = decoder.feed(bytes);
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, errors::kIpcBadMagic);
  EXPECT_EQ(decoder.buffered_bytes(), 0U);
  ExpectLatched(decoder, failed.error());
}

TEST(FramingLatch, BadVersionLatches) {
  std::vector<std::uint8_t> bytes =
      MustEncode(MakeEnvelope(message_kind::request, 1, "v", {}));
  bytes[kWireVersionOffset] = 2;
  frame_decoder decoder;
  const auto failed = decoder.feed(bytes);
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, errors::kIpcUnsupportedVersion);
  EXPECT_EQ(decoder.buffered_bytes(), 0U);
  ExpectLatched(decoder, failed.error());
}

TEST(FramingLatch, UnknownKindLatches) {
  std::vector<std::uint8_t> bytes =
      MustEncode(MakeEnvelope(message_kind::request, 1, "k", {}));
  bytes[kWireKindOffset] = 6;
  frame_decoder decoder;
  const auto failed = decoder.feed(bytes);
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, errors::kIpcBadEnvelope);
  // The latched error keeps its own message, so it stays
  // distinguishable from the other kIpcBadEnvelope violations.
  EXPECT_EQ(failed.error().message, "unknown message kind");
  EXPECT_EQ(decoder.buffered_bytes(), 0U);
  ExpectLatched(decoder, failed.error());
}

TEST(FramingLatch, ReservedFlagsLatch) {
  std::vector<std::uint8_t> bytes =
      MustEncode(MakeEnvelope(message_kind::request, 1, "f", {}));
  bytes[kWireFlagsOffset] = 0x04;
  frame_decoder decoder;
  const auto failed = decoder.feed(bytes);
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, errors::kIpcBadEnvelope);
  EXPECT_EQ(failed.error().message, "reserved flag bits must be 0");
  EXPECT_EQ(decoder.buffered_bytes(), 0U);
  ExpectLatched(decoder, failed.error());
}

TEST(FramingLatch, BadTypeLengthLatches) {
  constexpr std::size_t kWireTypeLenOffset = 4 + 16;
  std::vector<std::uint8_t> bytes =
      MustEncode(MakeEnvelope(message_kind::request, 1, "t", {}));
  bytes[kWireTypeLenOffset] = 200;
  bytes[kWireTypeLenOffset + 1] = 0;
  frame_decoder decoder;
  const auto failed = decoder.feed(bytes);
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, errors::kIpcBadEnvelope);
  EXPECT_EQ(failed.error().message, "type length must be 1..128 bytes");
  EXPECT_EQ(decoder.buffered_bytes(), 0U);
  ExpectLatched(decoder, failed.error());
}

TEST(FramingLatch, EmptyFeedWhileLatchedReturnsStoredError) {
  frame_decoder decoder;
  const std::vector<std::uint8_t> bytes = {0xFF, 0xFF, 0xFF, 0xFF};
  const auto failed = decoder.feed(bytes);
  ASSERT_FALSE(failed.has_value());
  const auto empty = decoder.feed(std::vector<std::uint8_t>{});
  ASSERT_FALSE(empty.has_value());
  EXPECT_EQ(empty.error().code, failed.error().code);
  EXPECT_EQ(empty.error().message, failed.error().message);
  EXPECT_EQ(decoder.buffered_bytes(), 0U);
}

TEST(FramingLatch, PartialFrameResetDoesNotSplice) {
  const std::vector<std::uint8_t> frame_a =
      MustEncode(MakeEnvelope(message_kind::request, 7, "alpha", {1, 2, 3}));
  frame_decoder decoder;
  const std::vector<std::uint8_t> head(frame_a.begin(), frame_a.begin() + 10);
  const std::vector<envelope> partial = MustFeed(decoder, head);
  EXPECT_TRUE(partial.empty());
  EXPECT_EQ(decoder.buffered_bytes(), 10U);
  decoder.reset();
  EXPECT_EQ(decoder.buffered_bytes(), 0U);
  // The remainder of A alone must never decode as A: the pre-reset
  // bytes are gone, so the remainder is judged as a fresh stream.
  // (Its first 4 bytes read as a large length prefix, so the decoder
  // simply waits for a body that never completes A — the observable
  // proof is: no envelope comes out, and only the post-reset bytes
  // are buffered.)
  const std::vector<std::uint8_t> rest(frame_a.begin() + 10, frame_a.end());
  const auto spliced = decoder.feed(rest);
  ASSERT_TRUE(spliced.has_value());
  EXPECT_TRUE(spliced.value().empty());
  EXPECT_EQ(decoder.buffered_bytes(), rest.size());
  decoder.reset();
  // A fresh valid frame after reset decodes cleanly.
  const std::vector<std::uint8_t> frame_b =
      MustEncode(MakeEnvelope(message_kind::request, 8, "beta", {4}));
  const std::vector<envelope> decoded = MustFeed(decoder, frame_b);
  ASSERT_EQ(decoded.size(), 1U);
  EXPECT_EQ(decoded[0].correlation_id, 8U);
  EXPECT_EQ(decoded[0].type, "beta");
  EXPECT_EQ(decoder.buffered_bytes(), 0U);
}

TEST(FramingLatch, ResetPreservesOptions) {
  ipc_options options;
  options.max_frame_bytes = 32;
  frame_decoder decoder(options);
  // 22 fixed + 1 type + 20 payload = 43 > 32: oversize for these
  // options, so the decoder latches.
  const std::vector<std::uint8_t> big = MustEncode(
      MakeEnvelope(message_kind::request, 1, "m",
                   std::vector<std::uint8_t>(20, 0xAB)));
  const auto failed = decoder.feed(big);
  ASSERT_FALSE(failed.has_value());
  EXPECT_EQ(failed.error().code, errors::kIpcFrameTooLarge);
  decoder.reset();
  // After reset the SAME 32-byte limit still applies (options_
  // preserved): a small frame decodes, the big one still fails.
  const std::vector<envelope> small = MustFeed(
      decoder, MustEncode(MakeEnvelope(message_kind::request, 2, "m", {})));
  ASSERT_EQ(small.size(), 1U);
  const auto still_big = decoder.feed(big);
  ASSERT_FALSE(still_big.has_value());
  EXPECT_EQ(still_big.error().code, errors::kIpcFrameTooLarge);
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

// IPC-16/17 (defect sweep Commit 8): decoder bounds + latch audit.
// - A crafted payload_len near 2^32 is rejected (no wrap match).
// - feed() never buffers more than one max frame + prefix, even
//   when handed a huge chunk at once.
// - The latch holds after a violation and reset() clears it.
// - 10,000 small frames in one feed decode fully and fast
//   (read-offset decode, single compaction).
TEST(FramingDecoder, FramingDecoderBoundsAndLatch) {
  ipc_options opts;
  opts.max_frame_bytes = 256;
  frame_decoder decoder(opts);

  // Crafted payload_len = 0xFFFFFFFF with a plausible frame_len.
  envelope base;
  base.kind = message_kind::event;
  base.correlation_id = 0;
  base.type = "demo.event";
  base.payload = {1, 2, 3};
  const auto good = encode_frame(base, opts);
  ASSERT_TRUE(good.has_value());
  std::vector<std::uint8_t> crafted = good.value();
  // payload_len field sits after prefix(4) + fixed(18) + type(10).
  const std::size_t payload_len_at = 4 + 18 + base.type.size();
  crafted[payload_len_at] = 0xFF;
  crafted[payload_len_at + 1] = 0xFF;
  crafted[payload_len_at + 2] = 0xFF;
  crafted[payload_len_at + 3] = 0xFF;
  const auto rejected = decoder.feed(crafted);
  ASSERT_FALSE(rejected.has_value());
  EXPECT_EQ(rejected.error().code, qcore::ipc::errors::kIpcBadEnvelope);
  // Latch: the same error verbatim, buffering nothing.
  const auto latched = decoder.feed(good.value());
  ASSERT_FALSE(latched.has_value());
  EXPECT_EQ(latched.error().code, rejected.error().code);
  EXPECT_EQ(latched.error().message, rejected.error().message);
  EXPECT_EQ(decoder.buffered_bytes(), 0U);
  decoder.reset();
  const auto after_reset = decoder.feed(good.value());
  ASSERT_TRUE(after_reset.has_value());
  ASSERT_EQ(after_reset.value().size(), 1U);

  // Bounded buffering: feed a partial max-size frame in one huge
  // chunk of garbage-tail bytes; buffered bytes stay <= 4 + max.
  frame_decoder bounded(opts);
  std::vector<std::uint8_t> chunk;
  const auto one = encode_frame(base, opts);
  ASSERT_TRUE(one.has_value());
  // One valid frame + 100000 trailing zero bytes (next prefix = 0 ->
  // too-short frame error after the valid frame decodes... zeros
  // form frame_len 0, decided from the prefix).
  chunk.insert(chunk.end(), one.value().begin(), one.value().end());
  chunk.insert(chunk.end(), 100000U, 0U);
  const auto fed = bounded.feed(chunk);
  EXPECT_FALSE(fed.has_value());  // trailing garbage fails closed
  EXPECT_LE(bounded.buffered_bytes(), 4U + opts.max_frame_bytes);

  // 10,000 small frames, one feed.
  frame_decoder many(opts);
  std::vector<std::uint8_t> bulk;
  for (int i = 0; i < 10000; ++i) {
    const auto frame = encode_frame(base, opts);
    ASSERT_TRUE(frame.has_value());
    bulk.insert(bulk.end(), frame.value().begin(), frame.value().end());
  }
  const auto started = std::chrono::steady_clock::now();
  const auto decoded = many.feed(bulk);
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      std::chrono::steady_clock::now() - started);
  ASSERT_TRUE(decoded.has_value()) << decoded.error().to_string();
  EXPECT_EQ(decoded.value().size(), 10000U);
  EXPECT_EQ(many.buffered_bytes(), 0U);
  // Generous bound: the read-offset decoder is ~linear; the old
  // erase-per-frame loop was quadratic in the buffered size.
  EXPECT_LT(elapsed, std::chrono::milliseconds(5000));
}

}  // namespace
