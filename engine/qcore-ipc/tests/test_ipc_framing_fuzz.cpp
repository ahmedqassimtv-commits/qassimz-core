// GTest suite for qcore::ipc framing fuzz (Phase 04, Step 2).
//
// Deterministic by construction: a std::mt19937_64 seeded through
// std::seed_seq from a fixed constant drives every input — no time,
// no random_device, no environment. 10,000
// inputs feed frame_decoder::feed (pure random bytes alternating with
// mutated valid frames, delivered in random chunks), so the run is
// bit-for-bit reproducible on every machine and runs under
// ASan+UBSan like every other ipc test.
//
// Determinism note: only the engine's RAW output (rng()) is used,
// with plain arithmetic (modulo / shifts) to derive sizes and bytes.
// std::uniform_int_distribution is deliberately NOT used — its
// algorithm is implementation-defined, so it would differ between
// libstdc++ and MSVC STL. The mt19937_64 raw sequence is fully
// specified by the standard, so the same seed yields the same inputs
// on Linux and on the Windows CI runner.
#include "gtest/gtest.h"

#include <cstdint>
#include <random>
#include <string>
#include <vector>

#include "qcore/ipc/framing.hpp"
#include "qcore/ipc/protocol.hpp"

namespace {

using namespace qcore::ipc;

// Fixed seed: the run is bit-for-bit reproducible on every machine.
constexpr std::uint64_t kFuzzSeed = 20261130ULL;
constexpr int kFuzzInputs = 10000;
constexpr int kFuzzDeterminismInputs = 1000;

// Deterministic engine: seeded through std::seed_seq from the fixed
// constant, so the run is reproducible on every machine (seed_seq's
// output is fully specified by the standard) without seeding the
// engine directly from an integer constant.
std::mt19937_64 MakeFuzzRng() {
  const std::seed_seq::result_type low =
      static_cast<std::seed_seq::result_type>(kFuzzSeed & 0xFFFFFFFFU);
  const std::seed_seq::result_type high =
      static_cast<std::seed_seq::result_type>(kFuzzSeed >> 32U);
  std::seed_seq sequence{low, high};
  return std::mt19937_64(sequence);
}

std::vector<std::uint8_t> RandomBytes(std::mt19937_64& rng,
                                      std::size_t size) {
  std::vector<std::uint8_t> bytes;
  bytes.reserve(size);
  for (std::size_t i = 0; i < size; ++i) {
    bytes.push_back(static_cast<std::uint8_t>((rng() >> 32U) & 0xFFU));
  }
  return bytes;
}

// Builds a valid frame (random kind / type / payload), then flips 1..3
// bytes at random positions — a near-valid input that exercises the
// strict validation paths (magic, version, kind, flags, lengths).
std::vector<std::uint8_t> MutatedValidFrame(std::mt19937_64& rng) {
  envelope message;
  message.kind =
      static_cast<message_kind>(1 + static_cast<std::uint8_t>(rng() % 5U));
  const std::size_t type_len = 1 + static_cast<std::size_t>(rng() % 16U);
  message.type.reserve(type_len);
  for (std::size_t i = 0; i < type_len; ++i) {
    message.type.push_back(
        static_cast<char>('a' + static_cast<int>(rng() % 26U)));
  }
  message.payload =
      RandomBytes(rng, static_cast<std::size_t>(rng() % 64U));
  auto encoded = encode_frame(message);
  if (!encoded.has_value()) {
    return RandomBytes(rng, 32);
  }
  std::vector<std::uint8_t> bytes = std::move(encoded).take_value();
  const std::size_t flips = 1 + static_cast<std::size_t>(rng() % 3U);
  for (std::size_t i = 0; i < flips; ++i) {
    const std::size_t at =
        static_cast<std::size_t>(rng() % bytes.size());
    bytes[at] = static_cast<std::uint8_t>(bytes[at] ^ 0xFFU);
  }
  return bytes;
}

// The only error codes frame_decoder::feed can return.
bool IsDecoderError(int code) {
  return code == errors::kIpcBadMagic ||
         code == errors::kIpcUnsupportedVersion ||
         code == errors::kIpcFrameTooLarge ||
         code == errors::kIpcBadEnvelope;
}

// Structural invariants every successfully decoded envelope must hold.
void CheckDecoded(const std::vector<envelope>& decoded) {
  for (const envelope& message : decoded) {
    EXPECT_EQ(message.version, kIpcProtocolVersion);
    EXPECT_GE(message.kind, message_kind::handshake);
    EXPECT_LE(message.kind, message_kind::heartbeat);
    EXPECT_EQ(message.flags & kFlagReservedMask, 0);
    EXPECT_GE(message.type.size(), 1U);
    EXPECT_LE(message.type.size(), kMaxTypeLength);
  }
}

TEST(FramingFuzz, TenThousandFixedSeedInputs) {
  std::mt19937_64 rng = MakeFuzzRng();
  frame_decoder decoder;
  std::size_t decoded_total = 0;
  std::size_t error_total = 0;
  for (int i = 0; i < kFuzzInputs; ++i) {
    // Alternate the generators: even inputs are pure random bytes,
    // odd inputs are mutated valid frames.
    std::vector<std::uint8_t> input;
    if (i % 2 == 0) {
      input = RandomBytes(rng, static_cast<std::size_t>(rng() % 129U));
    } else {
      input = MutatedValidFrame(rng);
    }
    // Deliver in 1..3 random chunks: the incremental path must behave
    // exactly like a single feed.
    const std::size_t chunks = 1 + static_cast<std::size_t>(rng() % 3U);
    std::size_t offset = 0;
    for (std::size_t c = 0; c < chunks && offset < input.size(); ++c) {
      const std::size_t remaining = input.size() - offset;
      std::size_t take = remaining;
      if (c + 1 < chunks) {
        take = 1 + static_cast<std::size_t>(rng() % remaining);
      }
      const auto fed = decoder.feed(input.data() + offset, take);
      offset += take;
      if (!fed.has_value()) {
        // A structural violation: the decoder rejects the stream.
        // The code must be one of the decoder's own errors, and the
        // decoder recovers after reset() for the next input.
        EXPECT_TRUE(IsDecoderError(fed.error().code))
            << "input " << i << " code " << fed.error().code;
        ++error_total;
        decoder.reset();
        break;
      }
      decoded_total += fed.value().size();
      CheckDecoded(fed.value());
    }
  }
  // Sanity: the fuzz actually exercised both sides — random bytes must
  // have produced rejections, and mutated valid frames must have
  // produced decodes. (Fixed seed: these counts are identical on
  // every platform, so the assertions cannot flake.)
  EXPECT_GT(error_total, 0U);
  EXPECT_GT(decoded_total, 0U);
}

TEST(FramingFuzz, SplitFeedIsDeterministic) {
  std::mt19937_64 rng = MakeFuzzRng();
  for (int i = 0; i < kFuzzDeterminismInputs; ++i) {
    std::vector<std::uint8_t> input;
    if (i % 2 == 0) {
      input = RandomBytes(rng, static_cast<std::size_t>(rng() % 129U));
    } else {
      input = MutatedValidFrame(rng);
    }
    // Whole feed.
    frame_decoder whole;
    const auto whole_fed = whole.feed(input);
    // Same input, fed byte-by-byte: the final outcome must match the
    // whole feed exactly (same ok/err, same code, same envelopes).
    // The per-byte feeds are accumulated: each feed returns only the
    // envelopes completed by that byte.
    frame_decoder split;
    std::vector<envelope> split_decoded;
    bool split_failed = false;
    int split_code = 0;
    for (std::size_t offset = 0; offset < input.size(); ++offset) {
      const auto fed = split.feed(input.data() + offset, 1);
      if (!fed.has_value()) {
        split_failed = true;
        split_code = fed.error().code;
        break;
      }
      split_decoded.insert(split_decoded.end(), fed.value().begin(),
                           fed.value().end());
    }
    if (!whole_fed.has_value()) {
      ASSERT_TRUE(split_failed) << "input " << i;
      EXPECT_EQ(split_code, whole_fed.error().code) << "input " << i;
    } else {
      ASSERT_FALSE(split_failed) << "input " << i;
      const std::vector<envelope>& expected = whole_fed.value();
      ASSERT_EQ(split_decoded.size(), expected.size()) << "input " << i;
      for (std::size_t k = 0; k < expected.size(); ++k) {
        EXPECT_EQ(split_decoded[k].version, expected[k].version);
        EXPECT_EQ(split_decoded[k].kind, expected[k].kind);
        EXPECT_EQ(split_decoded[k].flags, expected[k].flags);
        EXPECT_EQ(split_decoded[k].correlation_id,
                  expected[k].correlation_id);
        EXPECT_EQ(split_decoded[k].type, expected[k].type);
        EXPECT_EQ(split_decoded[k].payload, expected[k].payload);
      }
    }
  }
}

}  // namespace
